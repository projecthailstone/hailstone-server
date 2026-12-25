import { expect, it } from 'vitest';
import { statusLabel, presetValue, parseChatQuery, serializeChatQuery, chatConflict, validChatReason, chatChanged, chatFields, chatFilters, chatProblem, chatWrite, ownerLabel, validOwnerSearch } from './chat';

const original = { id: '9', name: 'Trade', owner: '*System*', minstatus: '0', protected: true };
const fields = chatFields(original);

it('validates channel and reserved names, exact owner syntax and canonical status', () => {
	for (const name of ['0first', '_first', 'space name', 'trade!', 'x'.repeat(65)]) {
		expect(chatProblem('channels', { ...fields, name })).toBeTruthy();
		expect(chatProblem('reserved', { ...fields, name })).toBeTruthy();
	}
	for (const owner of ['*system*', 'Owner2', 'x'.repeat(65)]) expect(chatProblem('channels', { ...fields, owner })).toBeTruthy();
	for (const minstatus of ['-2', '0', '250']) expect(chatProblem('channels', { ...fields, name: 'A_2', owner: 'Finch', minstatus })).toBe('');
	for (const minstatus of ['-3', '-0', '251', '01', '1.5', '']) expect(chatProblem('channels', { ...fields, minstatus })).toBeTruthy();
});

it('preserves protection on the baseline and never forwards extra fields', () => {
	const input = { ...original, ownerId: '', extra: 'ignored' };
	expect(chatChanged('channels', input, fields)).toBe(false);
	expect(chatChanged('channels', input, { ...fields, minstatus: '7' })).toBe(true);
	expect(chatWrite('channels', input, { ...fields, minstatus: '7' }, ' update ')).toEqual({
		mode: 'channels', before: original, after: { name: 'Trade', owner: '*System*', minstatus: '7' }, reason: 'update',
	});
	expect(() => chatWrite('channels', input, null, 'delete')).toThrow();
	expect(() => chatWrite('channels', null, fields, ' ')).toThrow();
});

it('identifies active and missing owners without assuming older servers supply a lookup', () => {
	const player = { ...original, owner: 'Finch' };
	expect(ownerLabel(player)).toBe('Finch');
	expect(ownerLabel({ ...player, ownerId: '41' })).toBe('Finch #41');
	expect(ownerLabel({ ...player, ownerId: '' })).toBe('Finch (missing)');
	expect(ownerLabel({ ...original, ownerId: '' })).toBe('*System*');
	expect(chatWrite('channels', { ...player, protected: false, ownerId: '41' }, null, 'delete').before)
		.toEqual({ ...player, protected: false });
});

it('scopes chat filters and requires a bounded, nonempty owner query', () => {
	expect(Object.keys(chatFilters.saylinks)).toEqual(['duplicates']);
	expect(Object.keys(chatFilters.reserved)).toEqual(['duplicates', 'conflicts']);
	expect(Object.keys(chatFilters.channels)).toEqual(['secured', 'open', 'system', 'player', 'staff', 'missing', 'duplicates', 'conflicts']);
	for (const search of ['', '  ', 'Wren\n', 'é'.repeat(33)]) expect(validOwnerSearch(search)).toBe(false);
	expect(validOwnerSearch(' Finch ')).toBe(true);
	expect(validOwnerSearch('é'.repeat(32))).toBe(true);
});

it('requires explicit confirmation only for deleting system-owned channels', () => {
	const system = { ...original, protected: false };
	const player = { ...system, owner: 'Finch' };
	expect(() => chatWrite('channels', system, null, 'delete')).toThrow();
	expect(() => chatWrite('channels', original, null, 'delete', true)).toThrow();
	expect(() => chatWrite('channels', system, fields, 'edit', true)).toThrow();
	expect(() => chatWrite('channels', player, null, 'delete', true)).toThrow();
	expect(chatWrite('channels', system, null, 'delete', true)).toEqual({
		mode: 'channels', before: system, after: null, reason: 'delete', confirmSystemDelete: true,
	});
	expect(chatWrite('channels', player, null, 'delete')).toEqual({
		mode: 'channels', before: player, after: null, reason: 'delete',
	});
});

it('keeps reserved names and saylink phrases separate and measures UTF-8 length', () => {
	expect(chatWrite('reserved', null, fields, 'reserve')).toEqual({ mode: 'reserved', before: null, after: { name: 'Trade' }, reason: 'reserve' });
	expect(chatWrite('reserved', { id: '7', name: 'Trade' }, null, 'release').after).toBeNull();
	const phrase = 'é'.repeat(32);
	expect(chatWrite('saylinks', { id: '2', phrase: 'Old' }, { ...fields, phrase }, 'update')).toMatchObject({
		before: { id: '2', phrase: 'Old' }, after: { phrase },
	});
	for (const invalid of [phrase + 'a', '', ' padded', 'test ', 'test\nline', 'a\x7fb']) {
		expect(chatProblem('saylinks', { ...fields, phrase: invalid })).toBeTruthy();
	}
});

it('requires exact, independent confirmation for protected channel deletion', () => {
	const system = { ...original, protected: false };
	const player = { ...system, owner: 'Finch' };
	const lockedPlayer = { ...original, owner: 'Finch' };

	expect(() => chatWrite('channels', original, null, 'delete', true)).toThrow();
	expect(() => chatWrite('channels', original, null, 'delete', false, true)).toThrow();
	expect(() => chatWrite('channels', lockedPlayer, null, 'delete')).toThrow();
	expect(() => chatWrite('channels', lockedPlayer, null, 'delete', false, 1 as unknown as boolean)).toThrow();

	expect(chatWrite('channels', original, null, 'delete', true, true)).toEqual({
		mode: 'channels', before: original, after: null, reason: 'delete',
		confirmSystemDelete: true, confirmProtectedDelete: true,
	});
	expect(chatWrite('channels', lockedPlayer, null, 'delete', false, true)).toEqual({
		mode: 'channels', before: lockedPlayer, after: null, reason: 'delete', confirmProtectedDelete: true,
	});

	expect(() => chatWrite('channels', system, null, 'delete', true, true)).toThrow();
	expect(() => chatWrite('channels', player, null, 'delete', false, true)).toThrow();
	expect(() => chatWrite('channels', original, fields, 'edit', false, true)).toThrow();
	expect(() => chatWrite('channels', null, fields, 'add', false, true)).toThrow();
	expect(() => chatWrite('channels', original, fields, 'edit')).not.toThrow();

	expect(() => chatWrite('reserved', original, null, 'delete')).toThrow();
	expect(() => chatWrite('saylinks', original, null, 'delete')).toThrow();
});

const conflictRows = [
	['channels', { id: '9', name: '', owner: 'legacy owner!', minstatus: 'bad', protected: false }],
	['reserved', { id: '9', name: ' legacy name ' }],
	['saylinks', { id: '9', phrase: '' }],
] as const;

it.each(conflictRows)('parses %s conflicts, including legacy strings', (mode, current) => {
	expect(chatConflict(mode, { id: '9' }, { current })).toEqual(current);
});

it.each(conflictRows)('rejects malformed %s conflicts', (mode, current) => {
	const bad: unknown[] = [
		undefined, null, 'x', 1, [], {}, current,
		{ current: null }, { current: [] }, { current, extra: 1 },
		{ current: { ...current, extra: 1 } },
		{ current: { ...current, id: 9 } },
		{ current: { ...current, id: '10' } },
	];
	for (const key of Object.keys(current)) {
		const missing: Record<string, unknown> = { ...current };
		delete missing[key];
		bad.push({ current: missing }, { current: { ...current, [key]: null } });
	}
	for (const details of bad) expect(chatConflict(mode, { id: '9' }, details)).toBeNull();
	expect(chatConflict(mode, null, { current })).toBeNull();
});

it.each(['', '0', '-1', '1.5', '09', 'abc'])('rejects id %j even when it matches', id => {
	expect(chatConflict('reserved', { id }, { current: { id, name: 'x' } })).toBeNull();
});

it('limits chat reasons to 240 trimmed UTF-8 bytes', () => {
	for (const text of ['a'.repeat(240), '界'.repeat(80), '😀'.repeat(60), ' ' + '界'.repeat(80) + ' ']) {
		expect(validChatReason(text)).toBe(true);
	}
	for (const text of ['a'.repeat(241), '界'.repeat(80) + 'a', '😀'.repeat(60) + 'a', '   ', 'a\tb', 'a\x7fb']) {
		expect(validChatReason(text)).toBe(false);
	}
});

const defaults = { mode: 'channels', q: '', filter: '', offset: 0, record: '' };

it('parses and round-trips all fields', () => {
	const raw = { mode: 'reserved', q: 'Council', filter: 'duplicates', page: '2', record: '9007199254740993' };
	const parsed = parseChatQuery(raw);
	expect(parsed).toEqual({ mode: 'reserved', q: 'Council', filter: 'duplicates', offset: 50, record: '9007199254740993' });
	expect(serializeChatQuery(parsed!)).toEqual(raw);
});

it('applies and round-trips defaults', () => {
	expect(parseChatQuery({})).toEqual(defaults);
	expect(serializeChatQuery(parseChatQuery({})!)).toEqual({});
});

it.each<[string, Record<string, string>]>([
	['unknown mode', { mode: 'bad' }],
	['empty mode', { mode: '' }],
	['interior tab', { q: 'a\tb' }],
	['leading tab', { q: '\tabc' }],
	['trailing newline', { q: 'abc\n' }],
	['C1 control', { q: 'a\u0085b' }],
	['lone high surrogate', { q: '\ud800' }],
	['lone low surrogate', { q: '\udc00' }],
	['65 ASCII bytes', { q: 'a'.repeat(65) }],
	['68 UTF-8 bytes', { q: '𝑎'.repeat(17) }],
	['filter from another mode', { filter: 'secured', mode: 'reserved' }],
	['inherited filter key', { mode: 'reserved', filter: 'toString' }],
	['empty page', { page: '' }],
	['page 0', { page: '0' }],
	['exponent page', { page: '1e2' }],
	['fractional page', { page: '1.5' }],
	['page over maximum', { page: '85899347' }],
	['record 0', { record: '0' }],
	['leading zero record', { record: '09' }],
])('returns null for %s', (_, input) => {
	expect(parseChatQuery(input)).toBeNull();
});

it.each(['a'.repeat(64), '𝑎'.repeat(16)])('accepts q of exactly 64 bytes: %s', q => {
	expect(parseChatQuery({ q })).toEqual({ ...defaults, q });
});

it('applies the byte limit after trimming spaces', () => {
	const q = 'a'.repeat(64);
	expect(parseChatQuery({ q: `  ${q}  ` })?.q).toBe(q);
});

it('converts and round-trips the maximum page', () => {
	const parsed = parseChatQuery({ page: '85899346' });
	expect(parsed?.offset).toBe(4294967250);
	expect(serializeChatQuery(parsed!)).toEqual({ page: '85899346' });
});

it('matches only exact preset strings', () => {
	expect(statusLabel('80')).toBe('Quest Troupe');
	expect(presetValue('80')).toBe('80');
	for (const raw of ['', ' 80 ', '080', '80.0', '8e1', '0x50', '-0', '1.5', '42']) {
		expect(statusLabel(raw)).toBeNull();
		expect(presetValue(raw)).toBe('');
	}
});
