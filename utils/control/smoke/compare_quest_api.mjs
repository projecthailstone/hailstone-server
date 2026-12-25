// node utils/control/smoke/compare_quest_api.mjs /path/to/spire-source
// Compare the beta explorer's Lua categories against the actual local binding
// surface. Read parser sources as text only. No script execution or network.
import assert from 'node:assert/strict';
import { readdirSync, readFileSync } from 'node:fs';
import { resolve, join } from 'node:path';
import { fileURLToPath } from 'node:url';
import { questApiIndex } from '../../../hs-control/web/tools/quest-api.mjs';

if (process.argv.length !== 3) throw new Error('Provide the extracted Spire source directory.');
const beta = name => readFileSync(join(process.argv[2], 'internal/questapi', name + '.go'), 'utf8');
for (const [category, requirements] of Object.entries({
	methods: ['LuaMethod', 'ReturnType', 'Params', 'luaDefinitionMap'],
	events: ['EntityType', 'EventIdentifier', 'EventVars', 'parse->Event'],
	constants: ['ruletypes.h', 'luabind::value'],
})) {
	const parser = beta('file_parse_lua_' + category);
	for (const key of requirements) assert.ok(parser.includes(key), 'review beta ' + category + ' format, missing ' + key);
}

const root = fileURLToPath(new URL('../../../zone/', import.meta.url));
const read = file => readFileSync(resolve(root, file), 'utf8').replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, '');
const parser = read('lua_parser.cpp');
const entries = questApiIndex(root);
const rows = kind => entries.filter(row => row.kind === kind);
const known = new Set(entries.map(row => row.signature));
assert.equal(known.size, entries.length);
for (const row of [...rows('method'), ...rows('function')]) {
	assert.match(row.returnType, /^[\w ]+$/, row.signature);
	assert.ok(row.name === 'ChooseRandom' || !row.signature.includes('…'), row.signature);
}

// Count unique registered overloads, ignoring duplicate identical definitions.
// Use the active scope functions rather than C++ methods not exposed to Lua.
const expected = new Map();
const active = new Set([...parser.matchAll(/\b(lua_register_\w+)\(\)/g)].map(m => m[1]));
const forms = { '.def': 'method', 'luabind::def': 'function', 'luabind::value': 'constant',
	'.property': 'property', '.def_readwrite': 'property' };
const files = readdirSync(root).filter(file => file.endsWith('.cpp'));
for (const file of files.filter(name => name.startsWith('lua_'))) {
	for (const [, id, body] of read(file).matchAll(/luabind::scope (\w+)\(\)\s*\{([\s\S]*?)^}/gm)) {
		if (!active.delete(id)) continue;
		let scope = '';
		for (const line of body.split('\n')) {
			if (/luabind::(class_<|namespace_)/.test(line)) scope = line.split('"')[1];
			const binding = line.match(/(\.def|luabind::def|luabind::value|\.property|\.def_readwrite)\("(\w+)"/);
			if (!binding) continue;
			assert.ok(scope, id);
			const key = [forms[binding[1]], scope, binding[2]].join(' ');
			if (!expected.has(key)) expected.set(key, new Set());
			expected.get(key).add(line.trim().replace(/,$/, ''));
		}
	}
}
assert.deepEqual([...active], []);
// Raw quest registration replaces the old zone function at module startup.
assert.ok(expected.delete('function quest zone'));
const indexed = new Map();
for (const row of entries) {
	const key = [row.kind, row.scope, row.name].join(' ');
	if (expected.has(key)) indexed.set(key, (indexed.get(key) || 0) + 1);
}
for (const [key, bindings] of expected) assert.equal(indexed.get(key), bindings.size, key);
const raw = read('lua_quest_api_extra.cpp').split('void lua_register_quest_api_raw')[1];
const helpers = new Set([...raw.split('luaL_setfuncs')[0].matchAll(/\{"(\w+)",\s*Quest/g)].map(m => m[1]));
for (const [, name] of raw.split('kind :')[1].split('}')[0].matchAll(/"(\w+)"/g)) helpers.add(name);
helpers.add('data');
assert.deepEqual(new Set(rows('function').filter(r => !expected.has('function ' + r.scope + ' ' + r.name))
	.map(r => r.scope + '.' + r.name)), new Set([...helpers].map(name => 'quest.' + name)));
const rules = read('../common/ruletypes.h').split('\n').filter(line => /^RULE_\w+\(/.test(line) && line.includes(','))
	.map(line => line.split('(')[1].split(',').slice(0, 2).map(k => k.trim()).join(':'));
assert.deepEqual(rows('rule').map(row => row.signature.split('"')[1]).sort(), rules.sort());
console.log(rows('method').length, 'methods,', rows('function').length, 'functions,', rows('property').length,
	'properties,', rows('constant').length, 'constants,', rules.length, 'rule keys');

// Independently walk the event enum, callback table, mapped handlers, and
// literal event calls including those with default handlers.
const codes = read('event_codes.h').split('enum QuestEventID')[1].match(/EVENT_\w+/g);
const callbacks = parser.split('LuaEvents[_LargestEventID]')[1].split('};')[0].match(/event_\w+/g);
// The beta derives callback names from the Event constants. Verify both
// names independently where this server's parser dispatches another spelling.
const different = new Map();
const eventConstants = [...read('lua_general.cpp').matchAll(/luabind::value\("(\w+)",\s*static_cast<int>\((EVENT_\w+)\s*\)/g)];
for (const [, name, code] of eventConstants) {
	assert.ok(known.has('Event.' + name));
	const actual = callbacks[codes.indexOf(code)];
	if (actual !== 'event_' + name) different.set(name, actual);
}
assert.deepEqual(different, new Map([
	['aa_gained', 'event_aa_gain'], ['aa_exp_gained', 'event_aa_exp_gain'], ['read', 'event_read_item'],
]));
console.log(eventConstants.length, 'beta Event constants matched,', different.size, 'callback names corrected for runtime');
const byEvent = new Map();
for (const row of rows('event')) for (const {entity, event, fields} of row.events) {
	const key = entity + ':' + event;
	assert.ok(!byEvent.has(key), key);
	byEvent.set(key, fields);
	const canonical = event === 'EVENT_NPC_SLAY' ? 'EVENT_SLAY' : event.replace(/^(EVENT_SPELL_EFFECT(?:_BUFF_TIC)?)_BOT$/, '$1_CLIENT');
	assert.ok(codes.includes(canonical));
	assert.equal(row.name, callbacks[codes.indexOf(canonical)], key);
}
const handlers = new Map();
let handler;
for (const line of read('lua_parser_events.cpp').split('\n')) {
	if (line.startsWith('void handle_')) {
		handler = new Set();
		handlers.set(line.split('(')[0].slice(5), handler);
	}
	if (line.includes('lua_setfield(') && line.includes('"')) handler.add(line.split('"')[1]);
}
let mapped = 0;
for (const line of parser.split('\n').filter(line => line.includes('ArgumentDispatch[EVENT_'))) {
	const [entity, event, name] = line.trim().split(/ArgumentDispatch\[|\]\s*=\s*|;/);
	const key = entity + ':' + event;
	const fields = byEvent.get(key);
	assert.ok(fields && handlers.has(name), key);
	for (const field of handlers.get(name)) assert.ok(fields.some(path => path.split('.').at(-1) === field), key + ' ' + field);
	mapped++;
}
for (const file of files) {
	for (const [, type, event] of read(file).matchAll(/(?:parse->|Quests\(\)\.)Event(\w+)\(\s*(EVENT_\w+)/g)) {
		if (event === 'EVENT_ATTACK' || event === 'EVENT_AGGRO') continue;
		const entities = type === 'Mob' ? ['Player', 'Bot', 'Merc', 'NPC'] : type.match(/Bot|Merc|NPC|Player|Zone|Spell|Item|Encounter/g);
		assert.ok(entities, type);
		for (const entity of entities) assert.ok(byEvent.has(entity + ':' + event), type + ' ' + event);
	}
}
// Literal lua_setfield checks miss trade.itemN. Independently follow the
// vectors passed to the handlers, including the repeated NPC hand-in entries.
for (const [entity, file, lengths] of [['NPC', 'trading.cpp', [4]], ['Bot', 'bot.cpp', [1, 8]]]) {
	const calls = read(file).split(/EQ::ItemInstance\s*\*\s*insts\[/).slice(1)
		.filter(block => block.includes('Event' + entity + '(EVENT_TRADE,'));
	assert.deepEqual(calls.map(block => Number(block.split(']')[0])), lengths);
	const counts = calls.map((block, index) => {
		const [setup, args] = block.split('Event' + entity + '(EVENT_TRADE,');
		assert.match(args, /^[^\n]*&item_list\)/);
		assert.match(setup, /items\(insts, insts \+ std::size\(insts\)\)/);
		assert.match(setup, /item_list\(items\.begin\(\), items\.end\(\)\)/);
		const repeats = /for \(EQ::ItemInstance \*inst: items\)[^]*item_list\.emplace_back\(inst\)/.test(setup);
		assert.equal(repeats, entity === 'NPC');
		return lengths[index] * (repeats ? 2 : 1);
	});
	const expected = Array.from({ length: Math.max(...counts) }, (_, i) => 'trade.item' + (i + 1));
	assert.deepEqual(byEvent.get(entity + ':EVENT_TRADE').filter(path => path.startsWith('trade.item')), expected);
}
const reserved = ['event_aggro', 'event_attack', 'event_npc_slay', 'event_item_tick'];
assert.deepEqual(new Set(rows('event').map(row => row.name)), new Set(callbacks.filter(c => !reserved.includes(c))));
console.log(rows('event').length, 'callbacks,', mapped, 'explicit handler assignments,', byEvent.size, 'entity/event mappings');
