import { describe, expect, it } from 'vitest';
import { canonical, canonicalize, nameProblem, newQuest, newSayRule, newTradeRule, num, parseQuest, str, stepLine } from './questdoc';
import tillin from './fixtures/quests/tillin.json?raw';
import edge from './fixtures/quests/edge.json?raw';
import empty from './fixtures/quests/empty.json?raw';
import loose from './fixtures/quests/loose.json?raw';
import looseIn from './fixtures/quests/loose.in.json?raw';

// The same files are checked against the server's Canonicalize by tests/hs_control_quest_data_test.h.
describe('form model round trip', () => {
	it.each([
		['tillin', tillin],
		['edge', edge],
		['empty', empty],
		['loose', loose],
	])('%s: JSON in, the same bytes out', (_, text) => {
		expect(canonical(parseQuest(text))).toBe(text);
	});

	it('a document in any layout comes out canonical, as the server writes it', () => {
		expect(canonicalize(looseIn)).toBe(loose);
	});

	it('an edit changes only its own line', () => {
		const q = parseQuest(tillin);
		q.say[0].actions[0].text = 'Hail, {name}! Edited in the GUI.';
		const out = canonical(q);
		const a = tillin.split('\n');
		const b = out.split('\n');
		expect(b.length).toBe(a.length);
		expect(a.filter((l, i) => l !== b[i]).length).toBe(1);
		expect(canonical(parseQuest(out))).toBe(out);
	});

	it('keeps unknown kinds and arguments, in the server order', () => {
		const q = parseQuest(edge);
		const s = q.say[0].actions[4];
		expect(s.kind).toBe('zzz_future');
		expect(stepLine({ kind: 'x', zz: 1, text: 't', form: 'f', not: true, aa: [1] })).toBe(
			'{"kind": "x", "not": true, "form": "f", "text": "t", "aa": [1], "zz": 1}',
		);
	});

	it('fills defaults and sorts hand-in items', () => {
		const q = parseQuest('{"format": 1, "name": "a/b", "trade": [{"items": [{"item": 9}, {"item": 3, "count": 2}]}]}');
		expect(q.return_items).toBe('rule');
		expect(q.enabled).toBe(true);
		expect(q.trade[0].items).toEqual([
			{ item: 3, count: 2 },
			{ item: 9, count: 1 },
		]);
		expect(q.trade[0].conditions_when).toBe('before');
		expect(q.trade[0].stop).toBe(true);
	});

	it('refuses what the server refuses', () => {
		expect(() => parseQuest('{"format": 1, "name": "a", "bogus": 1}')).toThrow('unknown key "bogus"');
		expect(() => parseQuest('{"format": 2, "name": "a"}')).toThrow('not a known format');
		expect(() => parseQuest('{"name": "a"}')).toThrow('"format" is missing');
		expect(() => parseQuest('{"format": 1, "name": "a", "trade": [{"items": [{"item": 1}, {"item": 1}]}]}')).toThrow('listed twice');
		expect(() => parseQuest('{"format": 1, "name": "a", "say": [{"keywords": [{"text": ""}]}]}')).toThrow('is empty');
		expect(() => parseQuest('{"format": 1, "name": "a", "say": [{"actions": [{"kind": "Bad"}]}]}')).toThrow('not a kind name');
		expect(() => parseQuest('not json')).toThrow('not valid JSON');
	});

	it('writes numbers and strings as the server does', () => {
		expect(num(4)).toBe('4');
		expect(num(-0)).toBe('0');
		expect(num(-12.5)).toBe('-12.5');
		expect(num(0.001)).toBe('0.001');
		expect(num(0.00001)).toBe('1e-05');
		expect(num(1.5e20)).toBe('1.5e+20');
		expect(num(2 ** 53)).toBe('9007199254740992');
		expect(str('a"b\\c\n\t\u0001é')).toBe('"a\\"b\\\\c\\n\\t\\u0001é"');
	});

	it('new parts write as complete canonical rules', () => {
		const q = newQuest('test/New');
		q.say.push(newSayRule('hail'));
		q.trade.push(newTradeRule());
		const text = canonical(q);
		expect(canonical(parseQuest(text))).toBe(text);
		expect(text).toContain('"keywords": [{"match": "contains", "text": "hail"}]');
		expect(text).toContain('"money": {"platinum": 0, "gold": 0, "silver": 0, "copper": 0}');
	});

	it('checks quest names as the server does', () => {
		expect(nameProblem('qeynos/Captain_Tillin')).toBe('');
		expect(nameProblem('')).not.toBe('');
		expect(nameProblem('/a')).not.toBe('');
		expect(nameProblem('a/../b')).not.toBe('');
		expect(nameProblem('a b')).not.toBe('');
		expect(nameProblem('a.json/b')).not.toBe('');
		expect(nameProblem('x'.repeat(65))).not.toBe('');
	});
});
