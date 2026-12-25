import { expect, test, vi } from 'vitest';
import entries from 'virtual:quest-api';
import { parseQuestSource, readQuestSource } from './questSource';

const ERROR = 'Invalid quest source';
const nested = { entity: 'NPC', event: 'EVENT_SAY', fields: ['message', 'trade.item1'] };
const say = (extra: object = {}) => ({
	kind: 'event', scope: '', name: 'event_say', signature: 'event_say(e)', events: [nested], ...extra,
});
const parse = (...rows: unknown[]) => parseQuestSource(JSON.stringify(rows));

test('round-trips shipped signatures', () => {
	const result = parseQuestSource(JSON.stringify(entries));
	expect(result.map((row) => row.signature)).toEqual(entries.map((row) => row.signature));
});

test('accepts event_say with EVENT_SAY and keeps empty values', () => {
	expect(parse(say())).toEqual([say()]);
	expect(parse(say({ events: [], returnType: '' }))).toEqual([say({ events: [], returnType: '' })]);
});

test.each([
	null, say({ kind: 'alias' }), say({ name: 'say' }), say({ scope: 'día' }),
	say({ signature: '' }), say({ signature: 'x'.repeat(513) }), say({ signature: 'a\u0000b' }),
	say({ returnType: 'a\nb' }), say({ returnType: 'x'.repeat(129) }),
	say({ events: Array(33).fill(nested) }),
	say({ events: [{ ...nested, entity: 'é' }] }), say({ events: [{ ...nested, event: 'évt' }] }),
	say({ events: [{ ...nested, fields: Array(129).fill('f') }] }),
	say({ events: [{ ...nested, fields: ['a\u0000b'] }] }),
])('rejects invalid row %#', (row) => {
	expect(() => parse(row)).toThrow(ERROR);
});

test('rejects empty, oversized and duplicate lists', () => {
	expect(() => parse()).toThrow(ERROR);
	expect(() => parse(...Array.from({ length: 20001 }, (_, i) => say({ signature: `s${i}` })))).toThrow(ERROR);
	expect(() => parse(say(), say())).toThrow(ERROR);
});

test.each([0, 4 * 1024 * 1024 + 1])('rejects size %i before reading', async (size) => {
	const arrayBuffer = vi.fn();
	await expect(readQuestSource({ size, arrayBuffer } as unknown as File)).rejects.toThrow(ERROR);
	expect(arrayBuffer).not.toHaveBeenCalled();
});

test('rejects invalid UTF-8 inside otherwise valid JSON', async () => {
	const bytes = new TextEncoder().encode(JSON.stringify([say({ returnType: '~' })]));
	bytes[bytes.indexOf(126)] = 0x80;
	await expect(readQuestSource(new File([bytes], 'q.json'))).rejects.toThrow(ERROR);
});
