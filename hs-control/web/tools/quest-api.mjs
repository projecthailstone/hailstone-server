// Build an offline index from the Lua bindings shipped with this checkout.
// Only public registration metadata goes to the browser, never source bodies or rule values.
import { readFileSync, readdirSync } from 'node:fs';
import { join, resolve } from 'node:path';

function typeName(s) {
	return s.trim().replace(/\b(?:const\s+)?char\s*\*\s*/g, 'string ').replace(/\bconst\s+/g, '').replace(/\bLua_/g, '')
		.replace(/std::string/g, 'string').replace(/luabind::(?:adl::)?object/g, 'object').replace(/\s*[&*]\s*/g, ' ').trim();
}

function describe(binding, functions, method) {
	const cast = binding.match(/(?:\(|static_cast<)\s*([\w:<> &*]+)\((?:\w+::)?\*\)\(([^()]*)\)/);
	const target = binding.match(/&([\w:]+)\s*[,)]/)?.[1];
	// Inherited inline accessors from lua_ptr.h.
	if (target === 'Lua_Item::Null' || target === 'Lua_Item::Valid') return { params: '', returnType: 'bool' };
	const args = cast?.[2] ?? functions.get(target)?.args;
	const result = cast?.[1] ?? functions.get(target)?.result;
	const returnType = result ? typeName(result.replace(/^(?:inline|static)\s+/, '')) : undefined;
	if (args == null) return { params: '…', returnType };
	if (args.trim() === 'void' || !args.trim()) return { params: '', returnType };
	// Lua supplies the VM and method receiver. Free-function wrappers take
	// the receiver explicitly, while C++ member pointer casts omit it.
	const params = args.split(',').filter(param => !/\blua_State\s*\*/.test(param));
	if (method && target && !target.includes('::')) params.shift();
	return { params: params.map(typeName).join(', '), returnType };
}

function registrations(text, active, add) {
	// Direct function references have no cast. Match unambiguous definitions in
	// this translation unit. Leave unknown signatures explicitly unspecified.
	const functions = new Map();
	for (const [, result, name, args] of text.matchAll(/^([\w:<> ]+?(?:\s*[*&])?)[ \t]*\b([\w:]+)\s*\(([\w:<>*&,\s]*)\)\s*(?:const\s*)?\{/gm)) {
		functions.set(name, functions.has(name) ? null : { result, args });
	}
	for (const block of text.split(/(?=^luabind::scope\s+lua_register_)/m)) {
		const registration = block.match(/^luabind::scope\s+(lua_register_\w+)/)?.[1];
		if (!active.has(registration)) continue;
		let scope = '';
		for (const raw of block.split('\n')) {
			const line = raw.trim();
			const owner = line.match(/^(?:return\s+)?luabind::(?:class_<[^"]+>|namespace_)\("(\w+)"\)/);
			if (owner) scope = owner[1];
			if (!scope) continue;
			const binding = line.match(/^(\.def|\.def_readwrite|\.property|luabind::def|luabind::value)\("(\w+)"\s*,(.*)/);
			if (!binding) continue;
			const [, form, name, target] = binding;
			if (form === 'luabind::value') add('constant', scope, name, scope + '.' + name);
			else if (form === '.property' || form === '.def_readwrite') add('property', scope, name, scope + '.' + name);
			else {
				const method = form === '.def';
				const { params, returnType } = describe(target, functions, method);
				add(method ? 'method' : 'function', scope, name,
					scope + (method ? ':' : '.') + name + '(' + params + ')', { returnType });
			}
		}
	}
}

function eventEntries(parser, read, files, add) {
	const ids = [...read('event_codes.h').matchAll(/^\s*(EVENT_\w+)\b/gm)].map(m => m[1]);
	const table = parser.match(/LuaEvents\[_LargestEventID\]\s*=\s*\{([^}]+)\}/)?.[1];
	const names = [...(table || '').matchAll(/"(event_\w+)"/g)].map(m => m[1]);
	// ConvertLuaEvent maps two trailing Bot events onto existing Spell handlers
	// and suppresses attack and aggro before indexing LuaEvents.
	const conversions = parser.match(/QuestEventID LuaParser::ConvertLuaEvent\([^)]*\)\s*\{([\s\S]*?)^}/m)?.[1];
	const remap = new Map();
	for (const [, cases, result] of (conversions || '').matchAll(/((?:case EVENT_\w+:\s*)+)return (\w+);/g)) {
		for (const id of cases.match(/EVENT_\w+/g)) remap.set(id, result);
	}
	if (!names.length || names.length > ids.length || !remap.size || ids.slice(names.length).some(id => !remap.has(id)))
		throw new Error('Unrecognized Lua event table');
	const callbacks = new Map(ids.map((id, i) => [id, names[i]]));
	const events = new Map();
	for (const [id, name] of callbacks) {
		if (name && (remap.get(id) ?? id) === id) events.set(name, new Map());
	}
	const handlers = new Map();
	for (const [, handler, body] of read('lua_parser_events.cpp').matchAll(/^void (handle_\w+)\(([\s\S]*?)^ *}/gm)) {
		const fields = new Set();
		// Hand-ins create a nested table before assigning it to e.trade.
		const trade = body.includes('lua_createtable(');
		if (trade && !body.includes('"trade"')) throw new Error('Unrecognized nested Lua event table');
		let nested = false;
		for (const match of body.matchAll(/lua_createtable\(|lua_setfield\(L,\s*-2,\s*(?:"(\w+)"|(prefix\.c_str\(\)))\)/g)) {
			if (match[2]) {
				if (!nested || !['handle_npc_event_trade', 'handle_bot_trade'].includes(handler)
					|| !/fmt::format\("item\{\}",\s*i\s*\+\s*1\)/.test(body))
					throw new Error('Unknown dynamic Lua event field in ' + handler);
				// Possible fields, not guaranteed distinct items. trading.cpp passes four
				// NPC slots then repeats occupied entries. bot.cpp passes one or eight.
				for (let i = 1; i <= 8; i++) fields.add('trade.item' + i);
				continue;
			}
			if (!match[1]) { nested = true; continue; }
			if (match[1] === 'trade') nested = false;
			fields.add((nested ? 'trade.' : '') + match[1]);
		}
		handlers.set(handler, [...fields]);
	}
	const dispatch = new Map();
	function register(entity, event) {
		const code = remap.get(event) ?? event;
		if (code === '_LargestEventID') return;
		const callback = events.get(callbacks.get(code));
		if (!callback) throw new Error('Unknown Lua event ' + code);
		const handler = dispatch.get((entity === 'Merc' ? 'NPC' : entity) + code);
		const base = entity === 'Encounter' ? ['name'] : entity === 'Item' ? ['self', 'owner'] : ['self'];
		const fields = [...new Set([...base, ...(handlers.get(handler) ?? [])])];
		callback.set(entity + event, { entity, event, fields });
	}
	for (const [, entity, event, handler] of parser.matchAll(/(\w+)ArgumentDispatch\[(EVENT_\w+)\]\s*=\s*(handle_\w+);/g)) {
		if (!handlers.has(handler)) throw new Error('Unknown Lua event handler ' + handler);
		dispatch.set(entity + event, handler);
		register(entity, event);
	}
	// Events with no custom argument handler still have default fields.
	const groups = { Mob: ['Player', 'NPC', 'Bot', 'Merc'], BotMerc: ['Bot', 'Merc'],
		MercNPC: ['Merc', 'NPC'], BotMercNPC: ['Bot', 'Merc', 'NPC'] };
	for (const file of files) {
		const text = read(file);
		for (const [, entity, event] of text.matchAll(/\bEvent(Player|NPC|Bot|Merc|Item|Spell|Encounter|Zone|Mob|BotMerc|BotMercNPC|MercNPC)\(\s*(EVENT_\w+)\s*[,)]/g)) {
			for (const member of groups[entity] ?? [entity]) register(member, event);
		}
	}
	for (const [name, mappings] of events) {
		// EVENT_ITEM_TICK is reserved for ID compatibility, with no dispatch or callers.
		if (mappings.size) add('event', '', name, name + '(e)', { events: [...mappings.values()] });
	}
}

export function questApiIndex(root) {
	const entries = new Map();
	const add = (kind, scope, name, signature, metadata) => entries.set(kind + signature, { kind, scope, name, signature, ...metadata });
	const read = name => readFileSync(join(root, name), 'utf8').replace(/\/\*[\s\S]*?\*\/|\/\/[^\n]*/g, '');
	const parser = read('lua_parser.cpp');
	const active = new Set([...parser.matchAll(/^\s*(lua_register_\w+)\(\)/gm)].map(m => m[1]));
	if (!active.size) throw new Error('Unrecognized Lua registration format');
	const files = readdirSync(root).filter(file => file.endsWith('.cpp')).sort();
	eventEntries(parser, read, files, add);
	for (const file of files.filter(file => file.startsWith('lua_'))) {
		registrations(read(file), active, add);
	}
	// This server exposes rule names through eq.get_rule, not Rule constants.
	for (const [, category, key] of read('../common/ruletypes.h').matchAll(/^\s*RULE_(?:INT|REAL|BOOL|STRING)\((\w+),\s*(\w+),/gm)) {
		add('rule', 'Rule', key, 'eq.get_rule("' + category + ':' + key + '")', { returnType: 'string' });
	}
	const raw = read('lua_quest_api_extra.cpp').split('void lua_register_quest_api_raw(')[1];
	const extra = raw?.match(/luaL_Reg functions\[\]\s*=\s*\{([\s\S]*?)\};/)?.[1];
	const formats = raw?.match(/for \(const char\* kind : \{([^}]+)\}/)?.[1];
	if (!extra || !formats) throw new Error('Unrecognized raw Lua helpers');
	// Raw C functions return a stack count. Describe the Lua result, not that count.
	const helpers = new Map([
		['ChooseRandom', ['…', 'any']], ['handin', ['table items', 'bool']],
		['taskselector', ['table tasks', 'void']], ['taskselector_nocooldown', ['table tasks', 'void']],
		['commify', ['any value', 'string']], ['convert_money_to_string', ['table money', 'string']],
		['faction_level', ['', 'integer or nil']],
	]);
	for (const [, name] of extra.matchAll(/"(\w+)"/g)) {
		const [args, returnType] = helpers.get(name) ?? ['…', undefined];
		add('function', 'quest', name, 'quest.' + name + '(' + args + ')', { returnType });
	}
	for (const [, name] of formats.matchAll(/"(\w+)"/g)) {
		// lua_setfield runs after luabind registration and replaces quest.zone.
		for (const [key, row] of entries) {
			if (row.scope === 'quest' && row.name === name) entries.delete(key);
		}
		add('function', 'quest', name, 'quest.' + name + '(target, table handlers)', { returnType: 'void' });
	}
	if (raw.includes('lua_setfield(L, -2, "data")')) {
		add('function', 'quest', 'data', 'quest.data(string name[, table hooks])', { returnType: 'object' });
	}
	return [...entries.values()].sort((a, b) => a.signature < b.signature ? -1 : a.signature > b.signature ? 1 : 0);
}

export default function questApi() {
	const root = resolve(process.env.HS_LUA_ZONE_DIR || '../../zone');
	const id = 'virtual:quest-api';
	return {
		name: 'hailstone-quest-api',
		resolveId(source) { if (source === id) return '\0' + id; },
		load(source) {
			if (source !== '\0' + id) return;
			for (const file of readdirSync(root).filter(f => f.endsWith('.cpp'))) this.addWatchFile(join(root, file));
			this.addWatchFile(join(root, 'event_codes.h'));
			this.addWatchFile(join(root, '../common/ruletypes.h'));
			// Share scope and kind strings across entries in the lazy chunk.
			const rows = questApiIndex(root).map(({kind, scope, name, signature, returnType, events}) =>
				[kind, scope, name, signature, returnType ?? '', events ?? []]);
			return 'export default ' + JSON.stringify(rows) + '.map(([kind,scope,name,signature,returnType,events])=>({kind,scope,name,signature,returnType,events}))';
		},
	};
}
