import { expect, test } from 'vitest';
import entries from 'virtual:quest-api';

test('offline index follows the active Lua registration entry points and preserves overloads', () => {
	const signatures = new Set(entries.map(row => row.signature));
	for (const signature of ['Client:AccountID()', 'Client:GetAccountFlags()', 'Client:Popup2(string title, string text)', 'event_say(e)', 'Event.say', 'quest.spawnbotcount()',
		'quest.spawnbotcount(uint8)', 'quest.ChooseRandom(…)', 'quest.npc(target, table handlers)', 'MobList.entries', 'HateEntry.hate',
		'MySQLPreparedStmt:execute()', 'MySQLPreparedStmt:execute(object)', 'quest.data(string name[, table hooks])'])
		expect(signatures.has(signature), signature).toBe(true);
	expect(entries.some(row => row.signature.startsWith('quest.createBot(string firstname,'))).toBe(true);
	expect(entries.every(row => /^[A-Za-z0-9_]*$/.test(row.scope) && !/[{};\n]/.test(row.signature))).toBe(true);
});

test('reports Lua return types, active raw helpers and rule keys without embedding rule values', () => {
	const lookup = (signature: string) => entries.find(row => row.signature === signature);
	expect(lookup('Client:AccountID()')?.returnType).toBe('uint32');
	expect(lookup('Client:Popup2(string title, string text)')?.returnType).toBe('void');
	expect(lookup('Mob:GetName()')?.returnType).toBe('string');
	expect(lookup('Item:valid()')?.returnType).toBe('bool');
	expect(lookup('eq.get_rule("Character:MaxLevel")')).toMatchObject({ kind: 'rule', scope: 'Rule', returnType: 'string' });
	expect(entries.filter(row => row.scope === 'quest' && row.name === 'zone').map(row => row.signature))
		.toEqual(['quest.zone(target, table handlers)']);
});

test('uses runtime callback names and distinguishes event payloads for each entity', () => {
	const events = new Map(entries.filter(row => row.kind === 'event').map(row => [row.name, row.events]));
	for (const name of ['event_attack', 'event_aggro', 'event_npc_slay', 'event_item_tick']) expect(events.has(name)).toBe(false);
	expect(events.get('event_slay')?.some(e => e.event === 'EVENT_NPC_SLAY')).toBe(true);
	expect(events.get('event_say')).toContainEqual({ entity: 'NPC', event: 'EVENT_SAY', fields: ['self', 'other', 'message', 'language'] });
	expect(events.get('event_say')).toContainEqual({ entity: 'Player', event: 'EVENT_SAY', fields: ['self', 'message', 'language'] });
	const trade = events.get('event_trade')?.find(e => e.entity === 'NPC');
	expect(trade?.fields).toContain('trade.platinum');
	expect(trade?.fields).not.toContain('platinum');
});

test('indexes possible one-based dynamic item keys only inside NPC and Bot trade tables', () => {
	const trades = entries.find(row => row.name === 'event_trade' && row.kind === 'event')?.events;
	expect(trades?.map(row => row.entity).sort()).toEqual(['Bot', 'NPC']);
	for (const trade of trades ?? []) {
		expect(trade.fields.filter(key => key.includes('item'))).toEqual(
			Array.from({ length: 8 }, (_, i) => 'trade.item' + (i + 1)));
		expect(trade.fields).not.toContain('trade.prefix');
		expect(trade.fields.includes('trade.self')).toBe(trade.entity === 'NPC');
	}
});
