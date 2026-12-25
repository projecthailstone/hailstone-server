import { expect, it } from 'vitest';
import { choices, emoteGroups, emoteProblems, suggestedEmoteIds } from './emotes';

const line = { id: '13', emoteid: '42', event_: '0', type: '0', text: '100% ready, $name' };

it('suggests only blank IDs, keeping copied groups and operator entries intact', () => {
	const next = { id: '2147483647', emoteid: '4294967295' };
	expect(suggestedEmoteIds({}, next)).toEqual({ fill: next, notice: '' });
	expect(suggestedEmoteIds({ ...line, id: '' }, next).fill).toEqual({ id: next.id });
	expect(suggestedEmoteIds({ id: '13' }, next).fill).toEqual({ emoteid: next.emoteid });
	expect(suggestedEmoteIds(line, next).fill).toEqual({});
});

it('distinguishes exhaustion from invalid suggestions for both emote ID ranges', () => {
	expect(suggestedEmoteIds({}, { id: '', emoteid: '4' })).toEqual({ fill: { emoteid: '4' }, notice: 'No available line ID.' });
	expect(suggestedEmoteIds({ id: '13' }, { id: '', emoteid: '' }).notice).toBe('No available group ID.');
	expect(() => suggestedEmoteIds({}, { id: '2147483648', emoteid: '4' })).toThrow('Invalid');
	expect(() => suggestedEmoteIds({}, { id: '13', emoteid: '4294967296' })).toThrow('Invalid');
});

it('uses the runtime event and delivery codes, including zero', () => {
	expect(choices('event_')?.[4]).toBe('Hailed');
	expect(choices('type')?.[3]).toBe('Proximity');
	expect(emoteProblems(line)).toEqual({});
	expect(emoteProblems({ ...line, event_: '8', type: '3', emoteid: '4294967295' })).toEqual({});
});

it('rejects out-of-range codes, disabled groups and empty text', () => {
	const errors = emoteProblems({ id: '2147483648', emoteid: '0', event_: '9', type: '4', text: ' \t' });
	expect(Object.keys(errors)).toEqual(Object.keys(line));
	expect(emoteProblems({ ...line, text: 'a\0b' }).text).toBeTruthy();
});

it('measures the storage limit in UTF-8 bytes', () => {
	expect(emoteProblems({ ...line, text: 'é'.repeat(257) })).toEqual({});
	expect(emoteProblems({ ...line, text: 'é'.repeat(257) + '!' }).text).toBeTruthy();
});

it('shows affected groups once for updates, moves and deletions', () => {
	expect(emoteGroups(line, line)).toEqual(['42']);
	expect(emoteGroups(line, { emoteid: '43' })).toEqual(['42', '43']);
	expect(emoteGroups(line, null)).toEqual(['42']);
	expect(emoteGroups(null, { emoteid: '0' })).toEqual([]);
	expect(emoteGroups(line, { emoteid: '0042' })).toEqual(['42']);
	expect(emoteGroups({ emoteid: '4294967295' }, { emoteid: '4294967296' })).toEqual(['4294967295']);
	expect(emoteGroups({ emoteid: '42x' }, { emoteid: '-1' })).toEqual([]);
});
