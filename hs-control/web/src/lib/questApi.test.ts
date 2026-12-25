import { expect, it } from 'vitest';
import { globalScope, questMatches, questPage, eventFilter, eventHandler, exampleLines, exampleTerm } from './questApi';

const method = { kind: 'method', scope: 'Client', name: 'Say', signature: 'client:Say(message: string)' };
const event = { kind: 'event', scope: '', name: 'event_say', signature: 'function event_say(e)' };
const constant = { kind: 'constant', scope: 'Event', name: 'Say', signature: 'Event.Say' };
const entries = [method, event, constant];

it('searches all fields and keeps global events separate from Event constants', () => {
	expect(questMatches(entries, ' METHOD client  STRING say ', '', '')).toEqual([method]);
	expect(questMatches(entries, 'say', 'event', globalScope)).toEqual([event]);
	expect(questMatches(entries, 'say', '', 'Event')).toEqual([constant]);
	expect(questMatches(entries, 'say', 'method', 'Event')).toEqual([]);
});

it('keeps overloads, pages at fifty rows, and clamps to filtered results', () => {
	const overloads = Array.from({ length: 51 }, (_, index) => ({ ...method, signature: String(index) }));
	expect(questPage(overloads, 1).rows).toHaveLength(50);
	expect(questPage(overloads, 2)).toEqual({ current: 2, total: 2, rows: [overloads[50]] });
	expect(questPage([], 2)).toEqual({ current: 1, total: 1, rows: [] });
});

it('matches Lua return types and event exports within the selected entity', () => {
	const client = { ...method, returnType: 'uint32' };
	const say = { ...event, events: [
		{ entity: 'NPC', event: 'EVENT_SAY', fields: ['self', 'other', 'message'] },
		{ entity: 'Player', event: 'EVENT_SAY', fields: ['self', 'message'] },
	] };
	const rows = [client, say, constant];
	expect(questMatches(rows, 'uint32 client', '', '')).toEqual([client]);
	expect(questMatches(rows, 'npc e.other', 'event', globalScope, '', 'event_say')).toEqual([say]);
	expect(questMatches(rows, 'e.other', '', '', 'Player')).toEqual([]);
	expect(questMatches(rows, 'message', '', '', 'NPC', 'event_trade')).toEqual([]);
	expect(questMatches(rows, '', '', '', 'NPC')).toEqual([say]);
});

it('generates side-effect-free Lua stubs with safe fallback for dotted and reserved fields', () => {
	const stub = eventHandler('event_trade', { entity: 'NPC', event: 'EVENT_TRADE', fields: ['other', 'trade.gold', 'end', 'e'] });
	expect(stub).toContain('function event_trade(e)');
	expect(stub).toContain('local other = e.other');
	expect(stub).toContain('-- e.trade.gold');
	expect(stub).not.toContain('local end');
	expect(stub).not.toContain('local e =');
	expect(stub.endsWith('\nend')).toBe(true);
});

it('looks up local scripts by the call, event, property, constant or quoted rule key', () => {
	expect(exampleTerm(method)).toBe('Say(');
	expect(exampleTerm(event)).toBe('event_say');
	expect(exampleTerm(constant)).toBe('Event.Say');
	expect(exampleTerm({ ...method, kind: 'property', name: 'hate' })).toBe('.hate');
	expect(exampleTerm({ ...method, kind: 'rule', signature: 'eq.get_rule("Character:MaxLevel")' })).toBe('Character:MaxLevel');
});

it('numbers local matches and bounds the line context and result count', () => {
	const text = 'intro\r\nfunction event_say(e)\r\n    e.self:Say("Hail")\r\nend\r\ntail';
	expect(exampleLines(text, 'EVENT_SAY')).toEqual([{ number: 2, text: 'intro\nfunction event_say(e)\n    e.self:Say("Hail")\nend' }]);
	expect(exampleLines(text, 'missing')).toEqual([]);
	const many = exampleLines(('test' + 'x'.repeat(600) + '\n').repeat(80), 'test');
	expect(many).toHaveLength(50);
	expect(many[0].text.split('\n')[0]).toHaveLength(513);
});

it('accepts combined beta callback links and rejects unsupported entities', () => {
	expect(eventFilter({ event: 'npc-event_say' }, ['NPC'], ['event_say'])).toEqual({ entity: 'NPC', callback: 'event_say' });
	expect(eventFilter({ event: 'event_say', entity: 'NPC' }, ['NPC'], ['event_say'])).toEqual({ entity: 'NPC', callback: 'event_say' });
	expect(eventFilter({ event: 'bad-bad' }, ['NPC'], ['event_say'])).toEqual({ entity: '', callback: '' });
});

it('accepts legacy beta callback names in searches and links while keeping the Hailstone signature', () => {
	for (const [legacy, name] of [
		['event_aa_gained', 'event_aa_gain'],
		['event_aa_exp_gained', 'event_aa_exp_gain'],
		['event_read', 'event_read_item'],
	]) {
		const row = { ...event, name, signature: name + '(e)' };
		const matches = questMatches([...entries, row], 'GLOBAL ' + legacy.toUpperCase(), 'event', globalScope);
		expect(matches.map(entry => entry.signature)).toEqual([name + '(e)']);
		expect(eventFilter({ event: 'Player-' + legacy }, ['Player'], [name])).toEqual({ entity: 'Player', callback: name });
		expect(exampleTerm(row)).toBe(name);
	}
});
