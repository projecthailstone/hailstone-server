// A stand-in for hs-control's API, for walk.cjs: serves a built GUI (OUT of the build, bin/hs-control-web) with
// hs-control's security headers (the same CSP as http/router.cpp) and answers the routes the walk uses with fixed
// data, including a 409 on the first row put and a hand-made WebSocket (ticket, subscribe, a world event, a job's
// output, close 4401 on logout). GET /__log lists what it saw (cookies included, which must be none).
// Slice M8 adds the content routes (tables, search, a row and its references), change sets that hold the rows the
// walk puts (a conflict at the first validate, a rebase put), GET policy over the draft, and the admins routes.
// Slice M9 adds quest data: the list, the kind schema (the unit test fixture, the server's exact output), a check that
// echoes the document with the scripts naming it, Captain_Tillin's hs_quest row (the fixture), and a 409 on the first
// hs_quest put, when "someone else" changes the stored quest meanwhile.
//
//   node hs-control/web/walk/mock.mjs <built GUI dir> [port, default 3105]
import http from 'node:http';
import fs from 'node:fs';
import path from 'node:path';
import crypto from 'node:crypto';
import { isDeepStrictEqual } from 'node:util';
const ROOT = process.argv[2];
const PORT = Number(process.argv[3] || 3105);
const log = [];
const HDR = {
	'Content-Security-Policy': "default-src 'self'; script-src 'self'; connect-src 'self'; media-src 'self' blob:; frame-ancestors 'none'",
	'X-Content-Type-Options': 'nosniff',
	'Referrer-Policy': 'no-referrer',
	'X-Frame-Options': 'DENY',
	'Cache-Control': 'no-store',
};
const PERMS = ['players.read','players.manage','rules.read','logs.read','accounts.read','accounts.manage','deploy.read','deploy.run','deploy.rollback','cluster.read','cluster.manage','status.read','quests.read','content.read','changes.read','quests.test','quests.reload','changes.edit','changes.submit','changes.publish','changes.approve','quests.edit','content.apply','audit.read','audit.verify','admins.manage'];
const me = { id: 1, name: 'owner1', role: 'owner', permissions: PERMS, kind: 'web', via_token: false, must_change_password: false };
let conflictOnce = true;
const quest = { path: 'qeynos/Captain_Tillin.lua', body: 'function event_say(e)\n  e.self:Say("Hail")\nend\n', bytes: 40, base_hash: 'h1', attach: 'npc', checksum: 'c1', updated_at: 1765600000, updated_by: 'owner1' };
const cs = (id, state) => ({ id, title: 'edit ' + quest.path, description: null, state, created_by: 'dev1', created_by_id: 2, created_at: 1765600000, updated_at: 1765600000, submitted_at: state === 'submitted' ? 1765600100 : null, reviewed_by: null, reviewed_at: null, review_note: null, published_by: null, published_at: null, content_version: null, live_state: 'none', live_at: null, effects: null, reverts_id: null, git_commit: null, validation: null, approved_direct_edits: null,
	rows: [{ table: 'quest_scripts', key: { path: quest.path }, op: 'update', base_hash: 'h1', before: { path: quest.path, body: quest.body }, after: { path: quest.path, body: quest.body.replace('Hail', 'Hail, citizen') }, seq: 1 }] });
let wsClients = [];
// --- slice M8 ---
const C = (name, type, x = {}) => ({ name, type, data_type: type.replace(/[^a-z].*$/, ''), nullable: false, writable: true, hashed: true, has_default: false, default: null, auto_increment: false, unsigned: /unsigned/.test(type), utf8: true, ...x });
const npcFields = [
	['tinyint unsigned', { gender: '0', texture: '2', helmtexture: '0', armortint_red: '32', armortint_green: '64',
		armortint_blue: '96', class: '1', attack_delay: '30' }],
	['smallint unsigned', { race: '1' }],
	['int unsigned', { face: '2', luclin_hairstyle: '3', luclin_haircolor: '4', luclin_eyecolor: '1', luclin_eyecolor2: '2',
		luclin_beard: '1', luclin_beardcolor: '4', armortint_id: '0', d_melee_texture1: '42', d_melee_texture2: '43',
		aggroradius: '60', assistradius: '70', mindmg: '1', maxdmg: '2', npc_spells_id: '3002',
		merchant_id: '0', alt_currency_id: '0', npc_spells_effects_id: '0' }],
	['int', { bodytype: '1', npc_faction_id: '0', drakkin_heritage: '0', drakkin_tattoo: '0', drakkin_details: '0' }],
	['float', { size: '6', attack_speed: '-5' }],
	['bigint', { hp: '50' }],
	['smallint', { AC: '20', attack_count: '1' }],
	['varchar(30)', { ammo_idfile: 'IT44' }],
	['text', { special_abilities: '24,1' }],
];
const merchantDefaults = {
	faction_required: '-100', level_required: '0', min_status: '0', max_status: '255', alt_currency_cost: '0',
	classes_required: '65535', probability: '100', bucket_name: '', bucket_value: '', bucket_comparison: '0',
	min_expansion: '-1', max_expansion: '-1', content_flags: '', content_flags_disabled: '',
};
const lootFlags = { min_expansion: '-1', max_expansion: '-1', content_flags: null, content_flags_disabled: null };
const lootCash = { mincash: '10', maxcash: '45', avgcoin: '25', done: '1' };
const lootRoll = { multiplier: '2', droplimit: '1', mindrop: '0', probability: '75' };
const lootItem = { item_charges: '2', equip_item: '0', chance: '40', disabled_chance: '5', trivial_min_level: '2',
	trivial_max_level: '64', multiplier: '3', npc_min_level: '8', npc_max_level: '20' };
function lootSchema(name, key, fields) {
	const named = key.length === 1;
	return { name, section: 'loot', key, label: named ? 'name' : null, search: named ? ['name', 'id'] : key,
		refs: [], live: 'reload', reload: 'loot', editable: true, loaded: true, document: false,
		columns: [...key.map(k => C(k, 'int unsigned')), ...(named ? [C('name', 'varchar(100)', { max_length: 100 })] : []),
			...Object.entries(fields).map(([k, v]) => C(k, v === null ? 'varchar(100)' :
				['chance','disabled_chance','probability'].includes(k) ? 'float' : 'int', { nullable: v === null, has_default: true, default: v }))] };
}
function factionSchema(name, key, types) {
	const label = types.name ? 'name' : null;
	return { name, section: 'factions', key, label, search: label ? ['id','name'] : key, refs: [], live: 'reload', reload: 'factions',
		editable: true, loaded: true, document: false, columns: Object.entries(types).map(([column, type]) => C(column, type)) };
}
const taskDefaults = {
	type: '0', duration: '0', duration_code: '0', title: '', description: '', reward_text: '', reward_id_list: '',
	cash_reward: '0', exp_reward: '0', reward_method: '0', reward_points: '0', reward_point_type: '0', min_level: '0',
	max_level: '0', level_spread: '0', min_players: '0', max_players: '0', repeatable: '1', faction_reward: '0',
	completion_emote: '', replay_timer_group: '0', replay_timer_seconds: '0', request_timer_group: '0',
	request_timer_seconds: '0', dz_template_id: '0', lock_activity_id: '-1', faction_amount: '0', enabled: '1',
};
const activityDefaults = {
	req_activity_id: '-1', step: '0', activitytype: '0', target_name: '', goalmethod: '0', goalcount: '1',
	description_override: '', npc_match_list: '', item_id_list: '', item_list: '', dz_switch_id: '0',
	min_x: '0', min_y: '0', min_z: '0', max_x: '0', max_y: '0', max_z: '0', skill_list: '-1', spell_list: '0',
	zones: '', zone_version: '-1', optional: '0', list_group: '0',
};
function taskSchema(name, key, defaults = {}) {
	return { name, section: 'tasks', key, label: name === 'tasks' ? 'title' : null, search: name === 'tasks' ? ['title','id'] : key,
		refs: [], live: 'reload', reload: 'tasks', editable: true, loaded: true, document: false,
		columns: [...key.map(column => C(column, 'int unsigned')), ...Object.entries(defaults).map(([column, value]) =>
			C(column, value === '' ? 'text' : /_[xyz]$/.test(column) ? 'float' : 'int', { has_default: true, default: value }))] };
}
const TABLES = [
	taskSchema('tasks', ['id'], taskDefaults),
	taskSchema('task_activities', ['taskid','activityid'], activityDefaults),
	taskSchema('tasksets', ['id','taskid']),
	factionSchema('faction_list', ['id'], { id: 'int', name: 'varchar(49)', base: 'smallint' }),
	factionSchema('faction_list_mod', ['id'], { id: 'int unsigned', faction_id: 'int unsigned', mod: 'smallint', mod_name: 'varchar(16)' }),
	factionSchema('faction_base_data', ['client_faction_id'], { client_faction_id: 'smallint', min: 'smallint', max: 'smallint',
		unk_hero1: 'smallint', unk_hero2: 'smallint', unk_hero3: 'smallint' }),
	factionSchema('npc_faction', ['id'], { id: 'int', name: 'varchar(64)', primaryfaction: 'int', ignore_primary_assist: 'tinyint' }),
	factionSchema('npc_faction_entries', ['npc_faction_id','faction_id'], { npc_faction_id: 'int unsigned',
		faction_id: 'int unsigned', value: 'int', npc_value: 'tinyint', temp: 'tinyint' }),
	{ name: 'merchantlist', section: 'merchants', key: ['merchantid','slot'], label: null, search: ['merchantid','item'],
		refs: [{ column: 'item', table: 'items', target: 'id', zero_is_none: false }], live: 'reload', reload: 'merchants',
		editable: true, loaded: true, document: false,
		columns: [C('merchantid','int'), C('slot','int unsigned'), C('item','int'),
			...Object.entries(merchantDefaults).map(([name, value]) =>
				C(name, value === '' ? 'varchar(100)' : 'int', { has_default: true, default: value }))] },
	{ name: 'db_str', section: 'strings', key: ['type', 'id'], label: 'value', search: ['value', 'id'], refs: [],
		live: 'feed', editable: true, loaded: true, document: false, columns: [C('type', 'int'), C('id', 'int'), C('value', 'text')] },
	{ name: 'auras', section: 'auras', key: ['type'], label: 'name', search: ['name', 'type', 'spell_id', 'npc_type'],
		refs: ['type', 'spell_id', 'npc_type'].map((column) => ({ column, table: column === 'npc_type' ? 'npc_types' : 'spells_new', target: 'id', zero_is_none: false })),
		live: 'on_demand', editable: true, loaded: true, document: false, columns: [C('name', 'varchar(64)', { max_length: 64 }),
			...['type', 'spell_id', 'npc_type', 'distance', 'aura_type', 'spawn_type', 'movement', 'duration', 'icon', 'cast_time'].map((name) => C(name, 'int'))] },
	{ name: 'items', section: 'items', key: ['id'], label: 'Name', search: ['id', 'Name'], refs: [], live: 'feed', editable: true, loaded: true, document: false,
		columns: [C('id','int'), C('Name','text'), ...['evoitem', 'evoid', 'evolvinglevel', 'evomax'].map((name) => C(name, 'int', { has_default: true, default: '0' }))] },
	{ name: 'items_evolving_details', section: 'items', key: ['id'], label: 'item_id', search: ['id', 'item_evo_id', 'item_id'],
		refs: [{ column: 'item_id', table: 'items', target: 'id', zero_is_none: false }],
		live: 'zone_boot', editable: true, loaded: true, document: false, columns: [
			...['id', 'item_evo_id', 'item_evolve_level', 'item_id', 'type'].map((name) => C(name, 'int unsigned')),
			C('sub_type', 'varchar(255)', { max_length: 255 }), C('required_amount', 'bigint')] },
	{ name: 'bot_spells_entries', section: 'bots', key: ['id'], label: 'spell_id', search: ['id','npc_spells_id','spell_id'], refs: [], live: 'reload', editable: true, loaded: true, document: false,
		columns: [...['id','npc_spells_id','spell_id','type','minlevel','maxlevel','priority','min_hp','max_hp','resist_adjust','bucket_comparison']
			.map(name => C(name,'int',{ has_default: true, default: '0' })),
			...['manacost','recast_delay'].map(name => C(name,'int',{ has_default: true, default: '-1' })),
			...['bucket_name','bucket_value'].map(name => C(name,'varchar(100)',{ has_default: true, default: '' }))] },
	{ name: 'npc_spells', section: 'npcs', key: ['id'], label: 'name', search: ['name','id'], refs: [], live: 'reload', editable: true, loaded: true, document: false, columns: [C('id','int'), C('name','varchar(64)'), C('parent_list','int')] },
	{ name: 'npc_spells_entries', section: 'npcs', key: ['id'], label: 'spellid', search: ['id','npc_spells_id','spellid'], refs: [], live: 'reload', editable: true, loaded: true, document: false,
		columns: ['id','npc_spells_id','spellid','type','minlevel','maxlevel','priority','manacost','recast_delay','resist_adjust','min_hp','max_hp']
			.map(name => C(name, 'int', { has_default: true, default: '0' })) },
	{ name: 'alternate_currency', section: 'currencies', key: ['id'], label: 'item_id', search: ['id', 'item_id'], refs: [{ column: 'item_id', table: 'items', target: 'id', zero_is_none: false }], live: 'reload', editable: false, read_only_why: 'Inspection only', loaded: true, document: false, columns: [C('id','int'), C('item_id','int')] },
	{ name: 'tradeskill_recipe', section: 'tradeskills', key: ['id'], label: 'name', search: ['name','id','tradeskill'],
		refs: [], live: 'on_demand', editable: true, loaded: true, document: false,
		columns: [C('id','int'), C('name','varchar(64)'), C('tradeskill','smallint'), C('skillneeded','smallint'),
			C('trivial','smallint'), C('learned_by_item_id','int'), C('notes','text'),
			...['enabled','quest','nofail','replace_container','must_learn','min_expansion','max_expansion'].map(name => C(name,'tinyint')),
			...['content_flags','content_flags_disabled'].map(name => C(name,'varchar(100)', { nullable: true }))] },
	{ name: 'tradeskill_recipe_entries', section: 'tradeskills', key: ['id'], label: 'item_id', search: ['recipe_id','item_id','id'], refs: [{ column: 'recipe_id', table: 'tradeskill_recipe', target: 'id', zero_is_none: false }], live: 'on_demand', editable: true, loaded: true, document: false,
		columns: ['id','recipe_id','item_id','componentcount','successcount','failcount','salvagecount','iscontainer'].map((name) => C(name,'int')) },
	{ name: 'npc_emotes', section: 'npcs', key: ['id'], label: 'text', search: ['text', 'emoteid', 'id'], refs: [], live: 'reload', reload: 'NPCEmotes', editable: true, loaded: true, document: false,
		columns: [C('id', 'int(11)'), C('emoteid', 'int(10) unsigned'), C('event_', 'tinyint(4)'), C('type', 'tinyint(4)'), C('text', 'text')] },
	{ name: 'npc_types', section: 'npcs', key: ['id'], label: 'name', search: ['name', 'id'], refs: [{ column: 'loottable_id', table: 'loottable', target: 'id', zero_is_none: true }], live: 'npc_types', editable: true, loaded: true, document: false,
		columns: [C('id', 'int(11)', { auto_increment: true }), C('name', 'varchar(64)', { max_length: 64 }), C('emoteid', 'int(10) unsigned', { has_default: true, default: '0' }), C('level', 'tinyint(2) unsigned', { has_default: true, default: '0' }), C('loottable_id', 'int(11) unsigned', { has_default: true, default: '0' }), C('runspeed', 'float', { has_default: true, default: '0' }), C('lastname', 'varchar(32)', { nullable: true, has_default: true, max_length: 32 }),
			...npcFields.flatMap(([type, fields]) => Object.keys(fields).map(name => C(name, type, { has_default: true, default: type === 'text' || type.startsWith('varchar') ? '' : '0' }))),
			C('updated', 'timestamp', { writable: false, hashed: false })] },
	lootSchema('loottable', ['id'], { ...lootCash, ...lootFlags }),
	lootSchema('lootdrop', ['id'], lootFlags),
	lootSchema('loottable_entries', ['loottable_id','lootdrop_id'], lootRoll),
	lootSchema('lootdrop_entries', ['lootdrop_id','item_id'], { ...lootItem, ...lootFlags }),
	{ name: 'spawngroup', section: 'spawns', key: ['id'], label: 'name', search: ['id', 'name'], refs: [], live: 'spawn_groups', editable: true, loaded: true, document: false,
		columns: [C('id', 'int'), C('name', 'varchar(50)'), C('spawn_limit', 'int', { has_default: true, default: '0' })] },
	{ name: 'spawnentry', section: 'spawns', key: ['spawngroupID', 'npcID'], label: null, search: ['spawngroupID', 'npcID'],
		refs: [{ column: 'spawngroupID', table: 'spawngroup', target: 'id', zero_is_none: false }, { column: 'npcID', table: 'npc_types', target: 'id', zero_is_none: false }],
		live: 'spawn_groups', editable: true, loaded: true, document: false, columns: [C('spawngroupID', 'int(11)'), C('npcID', 'int(11)'), C('chance', 'smallint(4)')] },
	{ name: 'spawn2', section: 'spawns', key: ['id'], label: null, search: ['id','spawngroupID','zone'], zone_column: 'zone',
		refs: [{ column: 'spawngroupID', table: 'spawngroup', target: 'id', zero_is_none: false }],
		live: 'spawn2', editable: true, loaded: true, document: false,
		columns: [C('id', 'int'), C('spawngroupID', 'int'), C('zone', 'varchar(32)'), C('version', 'int', { has_default: true, default: '0' }),
			...['x','y','z','heading'].map(name => C(name, 'float')), C('respawntime', 'int'),
			...['variance','pathgrid'].map(name => C(name, 'int', { has_default: true, default: '0' }))] },
	{ name: 'spells_new', section: 'spells', key: ['id'], label: 'name', search: ['name', 'id'], refs: [], live: 'feed', editable: true, loaded: true, document: false, columns: [C('id', 'int(11)'), C('name', 'varchar(64)', { max_length: 64 }), C('buffduration', 'int(11)')] },
	{ name: 'hs_client_policy', section: 'policy', key: ['section', 'name'], label: 'name', search: ['name', 'section', 'value'], refs: [], live: 'feed', editable: true, loaded: true, document: false, columns: [C('section', 'varchar(32)'), C('name', 'varchar(48)'), C('value', 'text'), C('note', 'varchar(255)')] },
	{ name: 'hs_quest', section: 'quests', key: ['name'], label: null, search: [], refs: [], live: 'document', editable: true, loaded: true, document: true, columns: [{ name: 'document', writable: true, hashed: true }] },
];
const ROWS = {
	db_str: [
		{ type: '0', id: '701', value: 'Winter banner' },
		{ type: '6', id: '701', value: 'Winter shield\nAbsorbs damage.' },
		{ type: '6', id: '702', value: 'Summer blessing' },
		...Array.from({ length:51 }, (_, index) => ({
			type:'13', id:String(800 + index), value:index ? 'Fixture class ' + index : 'Code 701',
		})),
	],
	auras: {
		20: { type: '20', name: 'Shield field', spell_id: '21', npc_type: '7', distance: '25', aura_type: '0', spawn_type: '0', movement: '0', duration: '60', icon: '-1', cast_time: '5' },
		21: { type: '21', name: 'Hidden trap', spell_id: '3', npc_type: '7', distance: '15', aura_type: '4', spawn_type: '2', movement: '1', duration: '90', icon: '3', cast_time: '0' },
	},
	items: {
		501: { id: '501', Name: 'Flour' }, 502: { id: '502', Name: 'Bread' }, 503: { id: '503', Name: 'Token' },
		601: { id: '601', Name: 'Ash Ring', evoitem: '1', evoid: '61', evolvinglevel: '1', evomax: '2' },
		602: { id: '602', Name: 'Ember Ring', evoitem: '1', evoid: '61', evolvinglevel: '2', evomax: '2' },
		603: { id: '603', Name: 'Flame Ring', evoitem: '0', evoid: '0', evolvinglevel: '0', evomax: '0' },
		604: { id: '604', Name: 'Ice Band', evoitem: '1', evoid: '62', evolvinglevel: '1', evomax: '1' },
		605: { id: '605', Name: 'Jade Band', evoitem: '1', evoid: '63', evolvinglevel: '1', evomax: '1' },
	},
	// Detail keys deliberately run opposite to stage order.
	items_evolving_details: {
		81: { id: '81', item_evo_id: '61', item_evolve_level: '2', item_id: '602', type: '2', sub_type: '0', required_amount: '50' },
		82: { id: '82', item_evo_id: '61', item_evolve_level: '1', item_id: '601', type: '1', sub_type: '2', required_amount: '15000' },
		83: { id: '83', item_evo_id: '62', item_evolve_level: '1', item_id: '604', type: '1', sub_type: '0', required_amount: '1000' },
	},
	npc_spells: {
		50: { id: '50', name: 'Apprentice', parent_list: '0' },
		3002: { id: '3002', name: 'Cleric', parent_list: '50' },
	},
	npc_spells_entries: {},
	bot_spells_entries: {},
	alternate_currency: { 91: { id: '91', item_id: '503', item_name: 'Token' } },
	tradeskill_recipe: {},
	tradeskill_recipe_entries: {
		1: { id: '1', recipe_id: '8', item_id: '15', iscontainer: '1', componentcount: '0', successcount: '0', failcount: '0', salvagecount: '0' },
		2: { id: '2', recipe_id: '8', item_id: '501', iscontainer: '0', componentcount: '2', successcount: '0', failcount: '0', salvagecount: '0' },
		3: { id: '3', recipe_id: '8', item_id: '502', iscontainer: '0', componentcount: '0', successcount: '1', failcount: '0', salvagecount: '0' },
	},
	npc_emotes: {
		31: { id: '31', emoteid: '42', event_: '4', type: '0', text: 'Hello, $name!' },
		32: { id: '32', emoteid: '42', event_: '4', type: '2', text: 'Over here!' },
	},
	npc_types: { 7: { id: '7', emoteid: '42', name: 'a_guard', level: '10', loottable_id: '55', runspeed: '1.25', lastname: null, updated: '2026-12-01 00:00:00' } },
	loottable: { 55: { id: '55', name: 'guard loot' }, 56: { id: '56', name: 'Supply cache' } },
	lootdrop: { 301: { id: '301', name: 'Gate supplies' } },
	spells_new: {
		3: { id: '3', name: 'Control Test Spell', buffduration: '10', new_icon: '703' },
		20: { id: '20', name: 'Shield field', buffduration: '10', effectid2: '351' },
		21: { id: '21', name: 'Hidden trap', buffduration: '15', effectid1: '99', new_icon: '701' },
		22: { id: '22', name: 'New aura', buffduration: '10' },
	},
};
// A cast without Persistent Effect can only be diagnosed when every effect slot is known.
for (const spell of Object.values(ROWS.spells_new))
	for (let i = 1; i <= 12; i++) spell['effectid' + i] ??= '254';
for (const [, fields] of npcFields) Object.assign(ROWS.npc_types[7], fields);
// The last member of the shared group is on a second page. Keep these NPCs
// available to the regular content reader as well as the spawn summary.
for (let i = 1; i <= 25; i++) {
	const id = String(100 + i);
	ROWS.npc_types[id] = { ...ROWS.npc_types[7], id, loottable_id: i === 1 ? '57' : '0', name: 'fixture_sentry_' + i, level: String(10 + i) };
	const list = String(4000 + i);
	ROWS.npc_spells[list] = { id: list, name: 'Empty list ' + i, parent_list: '0' };
}
ROWS.npc_types[126] = { ...ROWS.npc_types[7], id: '126', loottable_id: '0', name: 'silent_sentry', emoteid: '70' };
// Uppercase-first zone ordering puts this NPC before the lowercase fixture names.
ROWS.npc_types[102].name = 'Zfixture_sentry_2';
for (const [id, npc_spells_id, spellid] of [['100','3002','3'], ['101','50','20'], ['102','50','3']]) {
	ROWS.npc_spells_entries[id] = { id, npc_spells_id, spellid, type: '1', minlevel: '1', maxlevel: '60',
		priority: '2', manacost: '-1', recast_delay: '-1', resist_adjust: '0', min_hp: '0', max_hp: '0' };
}
const npcList = id => id === '126' ? '0' : '3002';
// Parent 50 contributes Shield field. The child supersedes the other parent spell by spell ID.
for (const [id,npc_spells_id,spell_id,type,minlevel,priority] of [
	['9','50','20','2','7','1'], ['10','3002','3','1','1','2'], ['11','50','3','1','4','12'],
]) {
	ROWS.bot_spells_entries[id] = { id,npc_spells_id,spell_id,type,minlevel,priority,maxlevel:'255',
		min_hp:'0',max_hp:'0',resist_adjust:'0',manacost:id === '9' ? '-2' : '-1',recast_delay:'-1',
		bucket_name:id === '10' ? 'guild_gate' : '',bucket_value:id === '10' ? 'member' : '',bucket_comparison:'0' };
}
ROWS.spawngroup = {
	7001: { id: '7001', name: 'Gate sentries', spawn_limit: '0' },
	7002: { id: '7002', name: 'North patrol', spawn_limit: '1' },
};
ROWS.spawnentry = [
	{ spawngroupID: '7001', npcID: '7', chance: '70' },
	{ spawngroupID: '7001', npcID: '101', chance: '30' },
	{ spawngroupID: '7002', npcID: '102', chance: '50' },
	{ spawngroupID: '7002', npcID: '125', chance: '50' },
];
ROWS.spawn2 = {};
for (const [id, spawngroupID, zone, version] of [['7101','7001','east','0'], ['7102','7001','west','1'], ['7103','7002','north','0']]) {
	ROWS.spawn2[id] = { id, spawngroupID, zone, version, x: '10', y: '20', z: '30', heading: '64', respawntime: '1200', variance: '0', pathgrid: '0' };
}
const npcGroups = id => ROWS.spawnentry.filter(row => row.npcID === id).map(row => row.spawngroupID);
const groupPoints = groups => Object.values(ROWS.spawn2).filter(row => groups.includes(row.spawngroupID));
const npcZones = id => [...new Set(groupPoints(npcGroups(id)).map(row => row.zone))].sort();
ROWS.npc_types[7].merchant_id = ROWS.npc_types[101].merchant_id = '4001';
ROWS.npc_types[125].merchant_id = '4026';
const merchants = Array.from({ length: 26 }, (_, i) => {
	const id = String(4001 + i);
	const slots = Array.from({ length: i + 2 }, (_, j) => {
		const item = i === 0 ? String(501 + j) : j === 26 ? '9901' : String(8001 + j);
		if (j < 26 && i > 0) ROWS.items[item] = { id: item, Name: 'Market supply ' + (j + 1) };
		return { merchantid: id, slot: String(i === 1 ? j : j + 1), item, ...merchantDefaults,
			...(j === 1 ? { level_required: '12', probability: '70', alt_currency_cost: '8', content_flags: 'winter' } : {}) };
	});
	return { id, slots };
});
ROWS.merchantlist = merchants.flatMap(m => m.slots);
const legacySlot = row => Number(row.slot) < 1 || Number(row.slot) > 500;
function merchantPage(q, res, detail) {
	const npcs = id => Object.values(ROWS.npc_types).filter(npc => npc.merchant_id === id)
		.map(npc => ({ id: npc.id, name: npc.name, zones: npcZones(npc.id) }));
	if (detail) {
		const list = merchants.find(m => m.id === q.get('id'));
		if (!list) return err(res, 404, 'missing', 'No such merchant.');
		const items = list.slots.map(row => {
			const item = ROWS.items[row.item];
			return { row, readOnly: legacySlot(row), name: item?.Name ?? null, price: item ? '1234' : null, icon: item ? '600' : null, stacksize: item ? '20' : null };
		});
		const last = Number(items.at(-1).row.slot);
		return json(res, 200, { id: list.id, npcs: npcs(list.id), items, nextSlot: last < 500 ? String(last + 1) : '' });
	}
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	const search = (q.get('q') || '').toLowerCase(), item = (q.get('item') || '').toLowerCase();
	const zone = q.get('zone'), version = q.get('version');
	if (!!zone !== !!version || !Number.isInteger(offset) || offset < 0 || !Number.isInteger(limit) || limit < 1 || limit > 100 ||
		[search, item].some(s => Buffer.byteLength(s) > 80 || (/^\d+$/.test(s) && (!Number(s) || Number(s) > 2147483647))))
		return err(res, 400, 'invalid', 'Check merchant filters.');
	const byId = /^\d+$/.test(search);
	const rows = merchants.filter(m => !item || m.slots.some(s => /^\d+$/.test(item)
		? Number(s.item) === Number(item) : ROWS.items[s.item]?.Name.toLowerCase().includes(item)))
		.map(m => ({ id: m.id, count: String(m.slots.length), npcs: npcs(m.id) }))
		.filter(m => (!byId || Number(m.id) === Number(search)) && ((!zone && (!search || byId)) ||
			m.npcs.some(n => (byId || n.name.toLowerCase().includes(search)) &&
				(!zone || groupPoints(npcGroups(n.id)).some(p => p.zone === zone && (version === '-1' || p.version === version))))));
	return json(res, 200, { total: rows.length, items: rows.slice(offset, offset + limit), nextId: String(Number(merchants.at(-1).id) + 1) });
}
Object.values(ROWS.npc_types).forEach((row, i) => {
	row.class = String(i && i % 4 === 0 ? 3 : 1 + i % 2);
	row.race = String(i && i % 5 === 0 ? 3 : 1 + (i >> 1) % 2);
	row.bodytype = i && i % 7 === 0 ? '3' : '1';
	row.hp = String(50 + 10 * i);
	row.mindmg = String(i);
	row.maxdmg = String(2 * i);
	row.npc_spells_id = npcList(row.id);
});
const npcIdentity = ({id, name, level, class: cls, race}) => ({ id, name, level, class: cls, race });
function spawnNpcs(q, res) {
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	const search = (q.get('q') || '').toLowerCase(), zones = q.get('zones')?.split(',').filter(Boolean) || [];
	if (!Number.isInteger(limit) || limit < 1 || limit > 100 || !Number.isInteger(offset) || offset < 0 ||
		zones.length > 32 || zones.some(zone => !/^[a-z0-9_]{1,32}$/.test(zone)))
		return err(res, 400, 'invalid', 'Check NPC and zone filters.');
	const rows = Object.values(ROWS.npc_types).map(npcIdentity)
		.filter(row => /^\d+$/.test(search) ? Number(row.id) === Number(search) : row.name.toLowerCase().includes(search))
		.map(row => ({ ...row, groups: npcGroups(row.id), zones: npcZones(row.id) }))
		.filter(row => (q.get('spawned') === '0' || row.zones.length) && (!zones.length || zones.some(zone => row.zones.includes(zone))));
	return json(res, 200, { total: rows.length, items: rows.slice(offset, offset + limit) });
}
function spawnGroups(q, res) {
	const npc = q.get('npc'), group = q.get('group');
	if (!!npc === !!group || !/^[1-9]\d*$/.test(npc || group)) return err(res, 400, 'invalid', 'Select one NPC or group.');
	const ids = npc ? npcGroups(npc) : [group];
	const items = ids.filter(id => ROWS.spawngroup[id]).map(id => ({
		group: ROWS.spawngroup[id], points: groupPoints([id]),
		entries: ROWS.spawnentry.filter(row => row.spawngroupID === id).map(row => ({ row, name: ROWS.npc_types[row.npcID]?.name ?? null })),
	}));
	return json(res, 200, { items });
}
const spawnOverrides = new Map([['7101/0', { id: '80', disabled: false }]]);
let nextOverride = 81;
function spawnStatus(point, instance) {
	const row = ROWS.spawn2[point];
	if (!row || !/^(0|[1-9]\d*)$/.test(instance) || Number(instance) > 65535) return null;
	const base = spawnOverrides.get(point + '/0') ?? null;
	const override = spawnOverrides.get(point + '/' + instance) ?? null;
	return { point, instance, zone: row.zone, version: row.version, group: row.spawngroupID,
		base, override, enabled: !(override ?? base)?.disabled };
}
function setSpawnStatus({before, action, reason}, res) {
	if (!before || !['enable','disable','reset'].includes(action) || typeof reason !== 'string' || !reason.trim() || Buffer.byteLength(reason.trim()) > 200)
		return err(res, 400, 'invalid', 'Check spawn action and reason.');
	const current = spawnStatus(before.point, before.instance);
	if (!current || !isDeepStrictEqual(current, before)) return err(res, 409, 'stale', 'Spawn status changed.');
	if (action === 'reset' ? !current.override : current.override?.disabled === (action === 'disable'))
		return err(res, 409, 'unchanged', 'Spawn status already matches.');
	const key = current.point + '/' + current.instance;
	if (action === 'reset') spawnOverrides.delete(key);
	else spawnOverrides.set(key, { id: current.override?.id ?? String(nextOverride++), disabled: action === 'disable' });
	return json(res, 200, { message: 'Spawn status updated.' });
}
function npcChoices(q, res) {
	const field = q.get('field'), text = (q.get('q') || '').toLowerCase();
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	const options = {
		loottable_id: Object.values(ROWS.loottable).map(({id, name}) => ({ id, name, count: String(ROWS.loottable_entries.filter(row => row.loottable_id === id).length) })),
		merchant_id: merchants.map(({ id, slots }, i) => ({ id, name: 'Test merchant ' + (i + 1), count: String(slots.length) })),
		npc_faction_id: Object.values(ROWS.npc_faction).map(({id, name}) => ({ id, name,
			count: String(ROWS.npc_faction_entries.filter(row => row.npc_faction_id === id).length) })),
		npc_spells_id: Object.values(ROWS.npc_spells).map(({id, name}) => ({ id, name,
			count: String(Object.values(ROWS.npc_spells_entries).filter(row => row.npc_spells_id === id).length) })),
		npc_spells_effects_id: [{ id: '71', name: 'Cold ward', count: '4' }, { id: '72', name: 'Fire ward', count: '2' }],
		alt_currency_id: Object.values(ROWS.alternate_currency).map(({id, item_name}) => ({ id, name: item_name, count: '1' })),
	};
	if (!Object.hasOwn(options, field) || !Number.isInteger(limit) || limit < 1 || limit > 100 ||
		!Number.isInteger(offset) || offset < 0 || Buffer.byteLength(text) > 80)
		return err(res, 400, 'invalid', 'Check NPC assignment parameters.');
	const matches = options[field].filter(row => /^\d+$/.test(text) ? Number(text) === Number(row.id) : row.name.toLowerCase().includes(text));
	return json(res, 200, { total: matches.length, items: matches.slice(offset, offset + limit) });
}
for (let n = 8; n <= 34; n++) {
	const id = String(n);
	ROWS.tradeskill_recipe[id] = { id, name: 'Valley brew ' + n, tradeskill: '65', skillneeded: '0',
		trivial: String(n * 5), enabled: '1', quest: '0', nofail: '0', replace_container: '0', must_learn: '0',
		learned_by_item_id: '0', notes: '', ...lootFlags };
}
Object.assign(ROWS.tradeskill_recipe[8], { name: 'Loaf', tradeskill: '60', trivial: '32', learned_by_item_id: '503', must_learn: '1' });
Object.assign(ROWS.tradeskill_recipe[9], { name: 'Sourdough', tradeskill: '60', skillneeded: '22', trivial: '65', notes: 'Starter' });
Object.assign(ROWS.tradeskill_recipe[10], { name: 'Test ale', enabled: '0' });
// Reserve #4 for the generic row editor's salvage draft. Entry #6 has two independent roles.
const recipeRows = ROWS.tradeskill_recipe_entries;
recipeRows[5] = { ...recipeRows[1], id: '5', recipe_id: '9' };
recipeRows[6] = { ...recipeRows[2], id: '6', recipe_id: '9', salvagecount: '1' };
recipeRows[7] = { ...recipeRows[3], id: '7', recipe_id: '9' };
recipeRows[8] = { ...recipeRows[7], id: '8', item_id: '503', successcount: '0', failcount: '1' };
recipeRows[9] = { ...recipeRows[3], id: '9', recipe_id: '10', item_id: '9901' };
function recipePage(q, res, detail) {
	const headers = Object.values(ROWS.tradeskill_recipe);
	const rows = Object.values(recipeRows);
	const entriesFor = id => rows.filter(entry => entry.recipe_id === id);
	const nextId = String(Number(headers.at(-1).id) + 1), nextEntry = String(Number(rows.at(-1).id) + 1);
	if (detail) {
		const id = q.get('id');
		const row = headers.find(recipe => recipe.id === id);
		if (!row) return err(res, 404, 'missing', 'No such recipe.');
		const entries = entriesFor(id), items = {};
		for (const key of [row.learned_by_item_id, ...entries.map(e => e.item_id)]) {
			if (ROWS.items[key]) items[key] = { name: ROWS.items[key].Name, icon: '600' };
		}
		return json(res, 200, { row, entries, items, nextId, nextEntry });
	}
	const text = (q.get('q') || '').toLowerCase(), skill = q.get('skill'), max = q.get('maxTrivial');
	const sort = q.get('sort') || 'name', direction = q.get('direction') || 'asc';
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	if (!['name','id','trivial','skillneeded'].includes(sort) || !['asc','desc'].includes(direction) ||
		Buffer.byteLength(text) > 80 || !Number.isInteger(offset) || offset < 0 || !Number.isInteger(limit) || limit < 1 || limit > 100 ||
		[skill, max].some(v => v && (!/^\d+$/.test(v) || Number(v) > 32767)))
		return err(res, 400, 'invalid', 'Check recipe filters.');
	const counts = {};
	for (const row of headers) counts[row.tradeskill] = (counts[row.tradeskill] || 0) + 1;
	const found = headers.filter(row => (!skill || skill === row.tradeskill) && (!max || Number(row.trivial) <= Number(max)) &&
		(row.name.toLowerCase().includes(text) || (/^\d+$/.test(text) && Number(text) === Number(row.id))));
	found.sort((a, b) => {
		const order = sort === 'name' ? a.name.localeCompare(b.name) : Number(a[sort]) - Number(b[sort]);
		return (direction === 'asc' ? order : -order) || Number(a.id) - Number(b.id);
	});
	const items = found.slice(offset, offset + limit).map(({id,name,tradeskill,skillneeded,trivial,enabled,quest}) =>
		({ id, name, tradeskill, skillneeded, trivial, enabled, quest, entries: String(entriesFor(id).length) }));
	return json(res, 200, { counts, total: found.length, items, nextId, nextEntry });
}
ROWS.tasks = {};
ROWS.tasksets = [{ id: '9', taskid: '11' }];
ROWS.task_activities = [];
for (let n = 11; n <= 36; n++) {
	const id = String(n);
	ROWS.tasks[id] = { id, ...taskDefaults, title: 'Valley task ' + n, type: '2' };
	const count = n === 11 ? 3 : n === 13 ? 2 : n === 14 ? 20 : 1;
	for (let i = 0; i < count; i++) {
		const activityid = String(n === 13 && i === 1 ? 2 : i);
		ROWS.task_activities.push({ taskid: id, activityid, ...activityDefaults,
			goalmethod: n === 11 ? '0' : '2', activitytype: n === 11 && !i ? '1' : '4',
			req_activity_id: n === 11 && i === 2 ? '0' : '-1',
			target_name: ['Alpha','Beta','Gamma'][i] ?? 'Target ' + i, description_override: 'Objective ' + activityid });
	}
}
Object.assign(ROWS.tasks[11], { title: 'Gate delivery', type: '1', min_players: '2', max_players: '6',
	faction_reward: '31', faction_amount: '5', lock_activity_id: '0', duration: '900' });
Object.assign(ROWS.tasks[12], { title: 'Gate blessing', faction_reward: '601',
	replay_timer_group: '77', request_timer_group: '88', replay_timer_seconds: '3600', request_timer_seconds: '300' });
ROWS.tasks[15].request_timer_group = '88';
ROWS.tasks[16].reward_method = '3';
const taskActivities = id => ROWS.task_activities.filter(row => row.taskid === id);
function taskDetail(q, res) {
	const id = q.get('id');
	if (!/^[1-9]\d*$/.test(id) || Number(id) > 2147483647 || q.size !== 1) return err(res, 400, 'invalid', 'Check task ID.');
	if (!Object.hasOwn(ROWS.tasks, id)) return err(res, 404, 'missing', 'No such task.');
	return json(res, 200, { row: ROWS.tasks[id], activities: taskActivities(id),
		sets: ROWS.tasksets.filter(row => row.taskid === id), classRestrictions: false });
}
function taskPage(q, res, choices) {
	const kind = q.get('kind'), text = (q.get('q') || '').toLowerCase();
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || (choices ? 20 : 25));
	if (Buffer.byteLength(text) > 80 || /[\x00-\x1f\x7f]/.test(text) || !Number.isInteger(limit) || limit < 1 || limit > 100 ||
		!Number.isInteger(offset) || offset < 0 || offset > 4294967295 || (/^\d+$/.test(text) && Number(text) > 4294967295))
		return err(res, 400, 'invalid', 'Check task filters.');
	const matches = (id, name) => name.toLowerCase().includes(text) || (/^\d+$/.test(text) && Number(id) === Number(text));
	let rows;
	if (choices) {
		const choice = (id, name, icon = null, uses = '0') => ({ id, name, icon, uses });
		if (kind === 'item') rows = Object.values(ROWS.items).map(row => choice(row.id, row.Name, '600'));
		else if (kind === 'npc') rows = Object.values(ROWS.npc_types).map(row => choice(row.id, row.name));
		else if (kind === 'zone') rows = mapZones.filter(zone => zone.version === '0').map(zone => choice(zone.number, zone.long + ' (' + zone.short + ')'));
		else if (kind === 'request' || kind === 'replay') {
			const timers = new Map();
			for (const task of Object.values(ROWS.tasks)) {
				const id = task[kind + '_timer_group'];
				if (id === '0') continue;
				const group = timers.get(id) ?? choice(id, task.title);
				group.uses = String(Number(group.uses) + 1);
				timers.set(id, group);
			}
			rows = [...timers.values()];
		} else return err(res, 400, 'invalid', 'Check task choice type.');
		rows = rows.filter(row => matches(row.id, row.name)).sort((a, b) => Number(a.id) - Number(b.id));
	} else {
		rows = Object.values(ROWS.tasks).filter(row => matches(row.id, row.title))
			.map(({id, title, type, enabled}) => ({ id, title, type, enabled, activities: String(taskActivities(id).length) }));
	}
	return json(res, 200, { total: rows.length, items: rows.slice(offset, offset + limit), ...(choices ? {} : { nextId: '37' }) });
}
ROWS.faction_list = {};
for (let n = 31; n <= 56; n++) {
	const name = n === 31 ? 'Gate faction' : n === 32 ? 'Harbor faction' : 'Valley faction ' + n;
	ROWS.faction_list[n] = { id: String(n), name, base: n === 31 ? '-50' : '0' };
}
ROWS.faction_list_mod = ['c1','d201','r1'].map((mod_name, i) => ({
	id: String(71 + i), faction_id: '31', mod_name, mod: ['25','-100','50'][i],
}));
ROWS.faction_list_mod.push({ id: '70', faction_id: '33', mod_name: 'c2', mod: '-50' });
ROWS.faction_base_data = {
	31: { client_faction_id: '31', min: '-1500', max: '1500', unk_hero1: '1', unk_hero2: '2', unk_hero3: '3' },
	33: { client_faction_id: '33', min: '-1000', max: '1000', unk_hero1: '0', unk_hero2: '0', unk_hero3: '0' },
};
ROWS.npc_faction = {
	601: { id: '601', name: 'Gate keepers', primaryfaction: '31', ignore_primary_assist: '0' },
	602: { id: '602', name: 'Field scouts', primaryfaction: '32', ignore_primary_assist: '1' },
	603: { id: '603', name: 'Empty template', primaryfaction: '0', ignore_primary_assist: '0' },
	604: { id: '604', name: 'Valley patrols', primaryfaction: '0', ignore_primary_assist: '0' },
};
// Keep the large assignment directory out of unrelated spawn and NPC search fixtures.
const patrols = Array.from({ length: 8295 }, (_, i) => ({
	id: String(20000 + i), name: 'patrol_' + String(i).padStart(4, '0'), level: '12', race: '1', class: '1',
}));
ROWS.npc_faction_entries = [['601','31'], ['601','32'], ['601','34'], ['602','32']].map(([npc_faction_id, faction_id], i) => ({
	npc_faction_id, faction_id, value: String(10 - 10 * i), npc_value: String(1 - i), temp: String(i),
}));
ROWS.npc_types[7].npc_faction_id = ROWS.npc_types[101].npc_faction_id = '601';
function factionRecord(kind, row, detail) {
	const ref = ({ id, name }, extra = '') => ({ id, name, extra });
	const { id } = row;
	const tasks = Object.values(ROWS.tasks).filter(task => task.faction_reward === id && (kind === 'npc') === (task.faction_amount === '0'))
		.map(task => ref({ id: task.id, name: task.title }));
	const counts = { tasks: String(tasks.length) };
	if (kind === 'npc') {
		const entries = ROWS.npc_faction_entries.filter(e => e.npc_faction_id === id)
			.map(row => ({ row, name: ROWS.faction_list[row.faction_id]?.name ?? null }));
		const npcs = id === '604' ? patrols : Object.values(ROWS.npc_types).filter(n => n.npc_faction_id === id)
			.map(({ id, name, level, race, class: cls }) => ({ id, name, level, race, class: cls }));
		Object.assign(counts, { entries: String(entries.length), npcs: String(npcs.length) });
		return { row, counts, primaryName: ROWS.faction_list[row.primaryfaction]?.name ?? '',
			...(detail ? { entries, npcs, tasks } : {}) };
	}
	const modifiers = ROWS.faction_list_mod.filter(m => m.faction_id === id);
	const standings = ROWS.npc_faction_entries.filter(e => e.faction_id === id).map(e => e.npc_faction_id);
	const primary = Object.values(ROWS.npc_faction).filter(n => n.primaryfaction === id);
	const templates = Object.values(ROWS.npc_faction).filter(n => primary.includes(n) || standings.includes(n.id))
		.map(n => ref(n, primary.includes(n) ? standings.includes(n.id) ? 'both' : 'primary' : 'standing'));
	const items = id === '31' ? [ref({ id: '503', name: ROWS.items[503].Name })] : [];
	Object.assign(counts, { modifiers: String(modifiers.length), primary: String(primary.length),
		standings: String(standings.length), items: String(items.length) });
	if (detail) counts.associations = '0';
	return { row, counts, primaryName: '', ...(detail ? { base: ROWS.faction_base_data[id] ?? null, modifiers, templates, items, tasks } : {}) };
}
function factionPage(q, res, detail) {
	const kind = q.get('kind'), text = (q.get('q') || '').toLowerCase();
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	if (!['npc','player'].includes(kind) || Buffer.byteLength(text) > 80 || !Number.isInteger(limit) || limit < 1 ||
		limit > 100 || !Number.isInteger(offset) || offset < 0) return err(res, 400, 'invalid', 'Check faction filters.');
	const records = kind === 'npc' ? ROWS.npc_faction : ROWS.faction_list;
	if (detail) {
		const id = q.get('id');
		if (!Object.hasOwn(records, id)) return err(res, 404, 'missing', 'No such faction.');
		return json(res, 200, factionRecord(kind, records[id], true));
	}
	const rows = Object.values(records).filter(row => row.name.toLowerCase().includes(text) || (/^\d+$/.test(text) && Number(row.id) === Number(text)))
		.sort((a, b) => a.name.localeCompare(b.name) || Number(a.id) - Number(b.id));
	const items = rows.slice(offset, offset + limit).map(row => factionRecord(kind, row, false));
	return json(res, 200, { total: rows.length, nextId: '1', nextMod: kind === 'player' ? '74' : '', items });
}
// A shared drop, an exclusive one and a separate table with broken references.
for (let n = 57; n <= 105; n++) ROWS.loottable[n] = { id: String(n), name: 'Fixture table ' + n };
for (const row of Object.values(ROWS.loottable)) Object.assign(row, lootCash, lootFlags);
ROWS.lootdrop[302] = { id: '302', name: 'Travel gear' };
ROWS.lootdrop[304] = { id: '304', name: 'Broken supplies' };
for (const row of Object.values(ROWS.lootdrop)) Object.assign(row, lootFlags);
ROWS.loottable_entries = [['55','301'],['55','302'],['56','301'],['57','303'],['57','304']]
	.map(([loottable_id, lootdrop_id]) => ({ loottable_id, lootdrop_id, ...lootRoll }));
ROWS.lootdrop_entries = [['301','501'],['301','502'],['302','503'],['304','501'],['304','9901']]
	.map(([lootdrop_id, item_id]) => ({ lootdrop_id, item_id, ...lootItem,
		min_expansion: '1', max_expansion: '6', content_flags: 'gate', content_flags_disabled: 'winter' }));
const lootUses = id => String(ROWS.loottable_entries.filter(row => row.lootdrop_id === id).length);
function lootDetail(id) {
	const loottable = ROWS.loottable[id] ?? null;
	const npcs = Object.values(ROWS.npc_types).filter(row => row.loottable_id === id)
		.map(({id, name, level, race}) => ({id, name, level, race}));
	const drops = ROWS.loottable_entries.filter(row => row.loottable_id === id).map(entry => ({
		entry, lootdrop: ROWS.lootdrop[entry.lootdrop_id] ?? null, uses: lootUses(entry.lootdrop_id),
		items: ROWS.lootdrop_entries.filter(item => item.lootdrop_id === entry.lootdrop_id).map(entry => ({
			entry, name: ROWS.items[entry.item_id]?.Name ?? null, icon: ROWS.items[entry.item_id] ? '600' : null,
		})),
	}));
	return { id, loottable, npcs, drops, globals: id === '56' ? '1' : '0' };
}
function lootPage(q, res, choices) {
	const kind = q.get('kind'), search = q.get('q') || '', drop = q.get('drop') || '', item = q.get('item') || '';
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || (choices ? 20 : 50));
	if ((choices && !['item','drop'].includes(kind)) || !Number.isInteger(limit) || limit < 1 || limit > 100 ||
		!Number.isInteger(offset) || offset < 0 || [search, drop, item].some(v => Buffer.byteLength(v) > 80))
		return err(res, 400, 'invalid', 'Check loot filters.');
	const matches = (value, id, name) => /^\d+$/.test(value) ? Number(id) === Number(value) : (name ?? '').toLowerCase().includes(value.toLowerCase());
	let rows;
	if (choices) {
		rows = kind === 'drop'
			? Object.values(ROWS.lootdrop).map(({id,name}) => ({ id, name, icon: null, uses: lootUses(id) }))
			: Object.values(ROWS.items).map(({id,Name}) => ({ id, name: Name, icon: '600',
				uses: String(ROWS.lootdrop_entries.filter(r => r.item_id === id).length) }));
		rows = rows.filter(row => matches(search, row.id, row.name));
	} else {
		rows = Object.values(ROWS.loottable).filter(row => matches(search, row.id, row.name)).map(row => lootDetail(row.id))
			.filter(({drops}) => (!drop && !item) || drops.some(d => matches(drop, d.entry.lootdrop_id, d.lootdrop?.name) &&
				(!item || d.items.some(i => matches(item, i.entry.item_id, i.name)))))
			.map(({id, loottable, npcs, drops}) => ({ id, name: loottable.name, mincash: loottable.mincash, maxcash: loottable.maxcash, drops: String(drops.length), npcs: String(npcs.length) }));
	}
	return json(res, 200, { total: rows.length, items: rows.slice(offset, offset + limit),
		...(choices ? {} : { nextId: '106', nextDrop: '305' }) });
}
function npcLoot(q, res) {
	const npc = ROWS.npc_types[q.get('id')];
	if (!npc) return err(res, 404, 'missing', 'NPC not found.');
	const { id, name, loottable_id } = npc;
	const { loottable, drops } = lootDetail(loottable_id);
	return json(res, 200, { id, name, loottable_id, loottable, drops });
}
function npcSpellPage(q, res, users) {
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 25);
	const search = (q.get('q') || '').toLowerCase(), list = q.get('id');
	if (!Number.isInteger(limit) || limit < 1 || limit > 100 || !Number.isInteger(offset) || offset < 0 ||
		(users && !/^[1-9]\d*$/.test(list))) return err(res, 400, 'invalid', 'Check spell list parameters.');
	const npcs = Object.values(ROWS.npc_types), entries = Object.values(ROWS.npc_spells_entries);
	const rows = users
		? npcs.filter(npc => npcList(npc.id) === list).map(({ id, name, level }) => ({ id, name, level, zones: npcZones(id) }))
		: Object.values(ROWS.npc_spells)
			.filter(row => /^\d+$/.test(search) ? Number(row.id) === Number(search) : row.name.toLowerCase().includes(search))
			.map(row => ({ ...row, spell_count: String(entries.filter(entry => entry.npc_spells_id === row.id).length),
				npc_count: String(npcs.filter(npc => npcList(npc.id) === row.id).length) }));
	return json(res, 200, { total: rows.length, items: rows.slice(offset, offset + limit) });
}
const npcOptions = {
	classes: { 0: 'Unknown', 1: 'Warrior', 2: 'Cleric', 3: 'Paladin' },
	races: { 0: 'Unknown', 1: 'Human', 2: 'Barbarian', 3: 'Erudite' },
	bodytypes: { 0: 'Unknown', 1: 'Humanoid', 3: 'Undead' },
	columns: { hp: 'number', name: 'text', mana: 'number', level: 'number' },
};
function npcSearch(q, res) {
	const offset = Number(q.get('offset') || 0), limit = Number(q.get('limit') || 50);
	const sort = q.get('sort') || 'id', direction = q.get('direction') || 'asc';
	const zone = q.get('zone'), version = q.get('version');
	if (!!zone !== !!version || (zone && (!/^[a-z0-9_]{1,32}$/.test(zone) || !/^(-1|0|[1-9]\d*)$/.test(version) || Number(version) > 32767)))
		return err(res, 400, 'invalid', 'Check zone short name and exact version.');
	const text = (q.get('q') || '').toLowerCase();
	const classes = q.get('classes')?.split(','), races = q.get('races')?.split(',');
	const compare = {
		eq: d => d === 0, ne: d => d !== 0, lt: d => d < 0, le: d => d <= 0, gt: d => d > 0, ge: d => d >= 0,
	};
	const op = q.get('levelOp') || 'eq';
	let filters;
	try { filters = JSON.parse(q.get('filters') || '[]'); } catch { filters = null; }
	if (!Array.isArray(filters) || filters.length > 8 || filters.some(f => !f || typeof f.value !== 'string' ||
		!Object.hasOwn(npcOptions.columns, f.field) || !(npcOptions.columns[f.field] === 'number'
			? Object.hasOwn(compare, f.op) : ['eq', 'ne', 'contains', 'lacks'].includes(f.op))) ||
		!Object.hasOwn(compare, op) || !['asc', 'desc'].includes(direction) ||
		!['id', 'name', 'zone_name', 'level', 'class', 'race', 'bodytype', 'hp', 'mindmg', 'maxdmg'].includes(sort) ||
		!Number.isInteger(limit) || limit < 1 || limit > 500 || !Number.isInteger(offset) || offset < 0)
		return err(res, 400, 'invalid', 'Check NPC search parameters.');
	const rows = Object.values(ROWS.npc_types).map((row, i) => {
		const { class: cls, race, hp, mindmg, maxdmg, assistradius, npc_spells_id, texture, helmtexture, gender } = row;
		const { bodytype, npc_faction_id } = row;
		return { ...npcIdentity(row), bodytype, hp, mindmg, maxdmg, mana: String(i * 20), assistradius, npc_spells_id, npc_faction_id, texture, helmtexture, gender,
			className: npcOptions.classes[cls], raceName: npcOptions.races[race], bodytypeName: npcOptions.bodytypes[bodytype] };
	}).filter(row => (/^\d+$/.test(text) ? Number(row.id) === Number(text) : row.name.toLowerCase().includes(text)) &&
		(!zone || groupPoints(npcGroups(row.id)).some(p => p.zone === zone && p.version === version)) &&
		(!q.get('level') || compare[op](Number(row.level) - Number(q.get('level')))) &&
		(!q.get('classes') || classes.includes(row.class)) && (!q.get('races') || races.includes(row.race)) &&
		(!q.get('bodytype') || Number(row.bodytype) === Number(q.get('bodytype'))) &&
		filters.every(({field, op, value}) => {
			if (npcOptions.columns[field] === 'number') return compare[op](Number(row[field]) - Number(value));
			const actual = row[field].toLowerCase(), wanted = value.toLowerCase();
			if (op === 'contains' || op === 'lacks') return actual.includes(wanted) === (op === 'contains');
			return compare[op](actual.localeCompare(wanted));
		}));
	const uppercase = name => Number(/^[A-Z\u00c0-\u00dc]/.test(name));
	rows.sort((a, b) => {
		const cmp = sort === 'zone_name' ? uppercase(b.name) - uppercase(a.name) || a.name.localeCompare(b.name)
			: sort === 'name' ? a.name.localeCompare(b.name) : Number(a[sort]) - Number(b[sort]);
		return (direction === 'desc' ? -cmp : cmp) || Number(a.id) - Number(b.id);
	});
	return json(res, 200, { rows: rows.slice(offset, offset + limit), more: rows.length > offset + limit,
		...(zone ? { total: rows.length } : {}),
		...(q.get('options') === '1' ? { options: npcOptions } : {}) });
}
function emoteGroup(q, res) {
	const offset = Number(q.get('offset') || 0);
	const members = Object.values(ROWS.npc_types).filter(npc => npc.emoteid === q.get('group'));
	const rows = members.slice(offset, offset + 25).map(({ id, name }) => ({
		id, name, zones: npcZones(id),
	}));
	return json(res, 200, { total: String(members.length), rows, more: members.length > offset + 25 });
}
function findContentRow(table, key) {
	const fields = TABLES.find(t => t.name === table)?.key;
	if (!fields || fields.length !== Object.keys(key).length) return null;
	if (table === 'npc_types' && key.id) {
		const patrol = patrols[Number(key.id) - 20000];
		if (patrol?.id === key.id) return { ...ROWS.npc_types[126], ...patrol, npc_faction_id: '604' };
	}
	return Object.values(ROWS[table] ?? {}).find(row => fields.every(k => row[k] === key[k])) ?? null;
}
// --- slice M9 ---
const FIX = new URL('../src/lib/fixtures/', import.meta.url);
const QUEST_SCHEMA = JSON.parse(fs.readFileSync(new URL('quest-schema.json', FIX), 'utf8'));
ROWS.hs_quest = { 'qeynos/Captain_Tillin': { name: 'qeynos/Captain_Tillin', document: fs.readFileSync(new URL('quests/tillin.json', FIX), 'utf8') } };
let questConflictOnce = true;
const questItems = () => Object.values(ROWS.hs_quest).map((r) => { const d = JSON.parse(r.document); return { name: r.name, title: d.title, enabled: d.enabled, say: d.say.length, trade: d.trade.length, updated_at: 1765600000, updated_by: 'owner1' }; });
const hashOf = (row) => crypto.createHash('sha256').update(JSON.stringify(row)).digest('hex');
let conflictAtValidate = true;
const sets = {};
let nextSet = 10;
const admins = [
	{ id: 1, name: 'owner1', role: 'owner', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'cli', last_login_at: 1765600000 },
	{ id: 2, name: 'dev1', role: 'content_developer', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'owner1', last_login_at: null },
];
const policy = [{ section: 'qol', name: 'npc_level', value: 'on', kind: 'boolean', server: false }, { section: 'client', name: 'min_build', value: '1.0.0', kind: 'version', server: true }];
const judged = (entries) => ({ entries, ok: true, errors: [], warnings: [], client: entries.filter((e) => !e.server).map((e) => `[${e.section}]\n${e.name} = ${e.value}`).join('\n\n') + '\n', client_bytes: 20, server: entries.filter((e) => e.server).map((e) => `${e.section}.${e.name} = ${e.value}`).join('\n') });
function newSet(title) {
	if (/\.lua$/.test(title) && sets[10]) return sets[10]; // the quest editor's walk saves into #10 each time
	const id = nextSet++;
	sets[id] = { ...cs(id, 'draft'), title, created_by: 'owner1', created_by_id: 1, rows: id === 10 ? cs(10, 'draft').rows : [] };
	return sets[id];
}
function putContent(id, b) {
	const set = sets[id];
	const t = TABLES.find((x) => x.name === b.table);
	if (!set || !t) return [404, { error: { code: 'not_found', message: 'no such change set or table' } }];
	const stored = b.table === 'hs_client_policy' ? (policy.find((e) => e.section === b.key.section && e.name === b.key.name) ? { ...b.key, value: policy.find((e) => e.section === b.key.section && e.name === b.key.name).value, note: '' } : null) : findContentRow(b.table, b.key);
	const prev = set.rows.find((r) => r.table === b.table && isDeepStrictEqual(r.key, b.key));
	if (b.table === 'hs_quest' && b.op !== 'delete' && questConflictOnce && ROWS.hs_quest[b.key.name]) {
		// someone published a newer Tillin meanwhile: the walk's first save is on a stale base
		questConflictOnce = false;
		const d = JSON.parse(ROWS.hs_quest[b.key.name].document);
		d.notes = 'changed meanwhile by dev1';
		ROWS.hs_quest[b.key.name] = { ...ROWS.hs_quest[b.key.name], document: JSON.stringify(d, null, '\t') + '\n' };
		log.push(`PUT409 ${id} hs_quest ${b.key.name}`);
		return [409, { error: { code: 'stale_base', message: 'the row changed since it was read' } }];
	}
	if (b.rebase) log.push('REBASE ' + JSON.stringify(b));
	if (b.table) log.push(`PUTROW ${id} ${b.table} ${JSON.stringify(b.key)} ${b.op} ${JSON.stringify(b.row ?? null)}`);
	const before = prev && !b.rebase ? prev.before : stored ? Object.fromEntries(Object.entries(stored).filter(([c]) => c !== 'updated')) : null;
	const after = b.op === 'delete' ? null : { ...(prev?.after ?? before ?? {}), ...(b.row ?? {}) };
	const row = { table: b.table, key: b.key, op: b.op || (stored ? 'update' : 'insert'), base_hash: stored ? hashOf(stored) : null, before, after, seq: set.rows.length + 1 };
	set.rows = [...set.rows.filter((r) => r !== prev), row];
	return [200, { changeset: id, table: b.table, key: b.key, op: row.op, base_hash: row.base_hash, problems: [], warnings: b.table === 'hs_client_policy' && !['npc_level', 'min_build'].includes(b.key.name) ? [{ path: '', line: 0, kind: 'column', message: `hs_client_policy: ${b.key.section}.${b.key.name} is not a key Hailstone knows (kept)`, error: false }] : [] }];
}
function json(res, code, body) { res.writeHead(code, { ...HDR, 'Content-Type': 'application/json' }); res.end(JSON.stringify(body)); }
function err(res, code, c, m, details) { json(res, code, { error: { code: c, message: m, details } }); }
const restarts = {
	revision: 1, now: 1765600000,
	targets: [{node: 'mock', name: 'zonehost-1'}, {node: 'mock', name: '@installation', members: ['world', 'zonehost-1']}], schedules: [], history: [],
	active: {id: 8, schedule_id: 2, name: 'Synthetic countdown', node: 'mock', process: '@installation',
		members: [{name: 'world', pid: 10, started_at: 1765599990, role: 'world'}, {name: 'zonehost-1', pid: 11, started_at: 1765599991, role: 'zone'}],
		restart_at: 1765600090, status: 'countdown', message: ''},
};
let nextSchedule = 3;
function changeRestart(body, res) {
	if (body.revision !== restarts.revision) return err(res, 409, 'stale', 'Schedule changed');
	if (body.action === 'cancel' && restarts.active?.status === 'countdown' && body.id === restarts.active.id) {
		restarts.history.unshift({ ...restarts.active, status: 'cancelled' });
		restarts.active = null;
	} else if (body.action === 'save') {
		const s = body.schedule;
		if (s.node !== 'mock' || !restarts.targets.some((t) => t.name === s.process) || 'next_run' in s) return err(res, 400, 'invalid', 'Invalid host or saved deadline');
		const row = { ...s, id: s.id || nextSchedule++, next_run: s.enabled ? s.once_at ?? 1765700000 : null };
		restarts.schedules = [...restarts.schedules.filter((x) => x.id !== row.id), row];
	} else if (body.action === 'delete' && restarts.schedules.some((s) => s.id === body.id)) {
		restarts.schedules = restarts.schedules.filter((s) => s.id !== body.id);
	} else return err(res, 400, 'invalid', 'Unexpected restart action');
	restarts.revision++;
	return json(res, 200, restarts);
}
const baseTitle = { skill_id: '-1', min_skill_value: '-1', max_skill_value: '-1', min_aa_points: '-1', max_aa_points: '-1',
	class: '-1', gender: '-1', char_id: '-1', status: '-1', item_id: '-1', suffix: '', title_set: '0' };
const definitions = {
	titles: [
		{ ...baseTitle, id:'41', prefix:'Scout', suffix:'of Frost', title_set:'6' },
		{ ...baseTitle, id:'42', prefix:'Baker', class:'1', skill_id:'0', char_id:'12', item_id:'501', title_set:'7' },
		{ ...baseTitle, id:'43', prefix:'Skilled', class:'1', skill_id:'0', min_skill_value:'5', max_skill_value:'50', min_aa_points:'3' },
		{ ...baseTitle, id:'44', prefix:'Guide', status:'10', title_set:'7' },
		...Array.from({length:48}, (_, i) => ({ ...baseTitle, id:String(101 + i), prefix:'Explorer ' + i })),
	],
	flags: [
		{ id: '51', flag_name: 'frost_gate', enabled: '1', notes: 'Winter spawns' },
		{ id: '52', flag_name: 'snow_gate', enabled: '0', notes: 'Snowfall' },
	],
};
const characters = [{ char_id: '11', name: 'Finch' }, { char_id: '12', name: 'Wren' }];
const titleGrants = [{ ...characters[0], title_set: '6' }];
let nextDefinition = 53;
let nextTitle = 149;
function titleDirectory(q, res) {
	const playerNames = !q.has('mockReader');
	const text = (q.get('q') || '').toLowerCase();
	const start = Number(q.get('offset') || 0);
	const matches = definitions.titles.filter(row => {
		const category = +row.item_id > 0 || +row.char_id >= 0 ? 'linked'
			: +row.skill_id >= 0 || +row.min_aa_points >= 0 || +row.max_aa_points >= 0 ? 'progression'
			: +row.title_set > 0 || +row.status >= 0 ? 'special' : '';
		const labels = [row.prefix, row.suffix, row.id, row.item_id, row.title_set, row.char_id, ROWS.items[row.item_id]?.Name];
		if (playerNames) labels.push(characters.find(c => c.char_id === row.char_id)?.name);
		return (!q.get('category') || q.get('category') === category) &&
			['class','skill_id'].every(key => !q.get(key) || q.get(key) === row[key]) &&
			labels.some(label => label?.toLowerCase().includes(text));
	});
	const sets = new Map();
	for (const row of definitions.titles) {
		const id = row.title_set;
		if (+id <= 0) continue;
		const entry = sets.get(id) ?? { id, count:'0', sample:(row.prefix + ' ' + row.suffix).trim() };
		entry.count = String(+entry.count + 1);
		sets.set(id,entry);
	}
	const rows = matches.slice(start, start + 50);
	const items = {}, names = {};
	for (const row of rows) {
		if (ROWS.items[row.item_id]) items[row.item_id] = ROWS.items[row.item_id].Name;
		const owner = characters.find(c => c.char_id === row.char_id);
		if (owner) names[owner.char_id] = owner.name;
	}
	return json(res, 200, { rows, more:matches.length > start + 50, total:matches.length,
		sets:[...sets.values()], items, ...(playerNames ? { characters:names } : {}) });
}
// Two kinds of reference move together while the flag definitions remain independent.
let referencedFlag = '51';
let flagRevision = 1;
const flagSnapshot = id => 'usage-' + id + '-' + flagRevision;
function listDefinitions(path, q, res) {
	let rows = definitions[path];
	if (path === 'flags' && q.get('action') === 'usage') {
		const id = q.get('id');
		rows = id === referencedFlag ? [
			{ table:'spawn2', column:'content_flags', count:2, samples:['7101','7102'] },
			{ table:'doors', column:'content_flags_disabled', count:1, samples:['802'] },
		] : [];
		return json(res,200,{rows,writable:true,snapshot:flagSnapshot(id)});
	} else if (path === 'titles' && q.get('action') === 'grants') {
		rows = titleGrants.filter(r => r.title_set === q.get('set'));
	} else if (path === 'titles' && q.get('action') === 'characters') {
		rows = characters;
	} else if (path === 'titles') return titleDirectory(q, res);
	const text = (q.get('q') || '').toLowerCase();
	const start = Number(q.get('offset') || 0);
	if (path === 'flags') {
		const matches = rows.filter(r => (!q.get('enabled') || q.get('enabled') === r.enabled) &&
			(r.id === text || [r.flag_name,r.notes].some(v => v.toLowerCase().includes(text))));
		const enabledCount = rows.filter(r => r.enabled === '1').length;
		return json(res,200,{rows:matches.slice(start,start + 50),more:matches.length > start + 50,
			total:matches.length,enabledCount,disabledCount:rows.length - enabledCount});
	}
	const matches = rows.filter(r => Object.values(r).some(v => String(v).toLowerCase().includes(text)));
	return json(res, 200, { rows: matches.slice(start, start + 50), more: matches.length > start + 50 });
}
function changeDefinition(path, body, res) {
	if (!body.reason?.trim()) return err(res, 400, 'invalid', 'Provide a reason');
	const { action, row, before } = body;
	if (action === 'reload') return json(res, 200, { message: 'Reload requested' });
	if (path === 'titles' && ['grant', 'revoke'].includes(action)) {
		const name = characters.find(r => Number(r.char_id) === body.char_id)?.name;
		if (!name || body.set !== 6 || !Number.isInteger(body.char_id)) return err(res, 400, 'invalid', 'Unknown set or character');
		const index = titleGrants.findIndex(r => Number(r.char_id) === body.char_id && Number(r.title_set) === body.set);
		if ((action === 'grant') === (index >= 0)) return err(res, 409, 'stale', 'Grant changed');
		if (action === 'grant') titleGrants.push({ char_id: String(body.char_id), name, title_set: String(body.set) });
		else titleGrants.splice(index, 1);
		return json(res, 200, { message: 'Title grant updated' });
	}
	const rows = definitions[path];
	const index = rows.findIndex(r => r.id === row?.id);
	if (action === 'save' && before === null && row?.id === '0') {
		rows.push({ ...row, id: String(path === 'titles' ? nextTitle++ : nextDefinition++) });
	} else {
		if (index < 0 || !isDeepStrictEqual(rows[index], before)) return err(res, 409, 'stale', 'Definition changed');
		if (path === 'flags' && ['rename','replace','remove'].includes(action)) {
			if (row.id !== referencedFlag || body.snapshot !== flagSnapshot(row.id))
				return err(res,409,'stale','Flag usage changed');
			if (action === 'rename') {
				if (!isDeepStrictEqual({...before,flag_name:row.flag_name},row) ||
					!/^[A-Za-z0-9_-]{1,64}$/.test(row.flag_name) ||
					rows.some(r => r.flag_name.toLowerCase() === row.flag_name.toLowerCase()))
					return err(res,400,'invalid','Unexpected rename');
				rows[index] = row;
			} else {
				if (!isDeepStrictEqual(row,before)) return err(res,400,'invalid','Unexpected definition change');
				if (action === 'replace' && !rows.some(r => r.id !== row.id && isDeepStrictEqual(r,body.replacement)))
					return err(res,409,'stale','Replacement changed');
				referencedFlag = action === 'replace' ? body.replacement.id : null;
			}
			flagRevision++;
			return json(res,200,{message:'Flag references updated'});
		}
		if (path === 'flags' && row.id === referencedFlag && (action === 'delete' || row.flag_name !== before.flag_name))
			return err(res, 409, 'in_use', 'Flag is referenced');
		if (action === 'save') rows[index] = row;
		else if (action === 'delete' && isDeepStrictEqual(before, row)) rows.splice(index, 1);
		else return err(res, 400, 'invalid', 'Unexpected definition action');
	}
	return json(res, 200, { message: 'Definition updated' });
}
const rules = {
	id: 1, name: 'default',
	values: { 'Zone:First': '1', 'Zone:Second': '2', 'Zone:Toggle': 'true', 'Zone:Rate': '1.25', 'Zone:Other': 'Read only' },
	stored: { 'Zone:First': '9' },
	types: { 'Zone:First': 'int', 'Zone:Second': 'int', 'Zone:Toggle': 'bool', 'Zone:Rate': 'real' },
	notes: { 'Zone:First': 'Test integer setting' }, inactiveToggle: 'true',
};
function changeRule({ id, name, before, value, reason, confirm }, res) {
	const inactive = id !== rules.id;
	const current = inactive ? (id === 2 && name === 'Zone:Toggle' ? rules.inactiveToggle : undefined) : rules.stored[name];
	if ((inactive && (confirm !== true || before == null)) || before !== (current ?? null)) return err(res, 409, 'stale', 'Rule changed');
	const type = rules.types[name];
	const valid = (type === 'int' && /^-?\d+$/.test(value) && Number(value) >= -2147483648 && Number(value) <= 2147483647) ||
		(type === 'real' && /^-?(?:\d+(?:\.\d*)?|\.\d+)(?:[eE][+-]?\d+)?$/.test(value) && Number.isFinite(Math.fround(Number(value)))) ||
		(type === 'bool' && ['true', 'false'].includes(value));
	if (!reason?.trim() || typeof value !== 'string' || !valid)
		return err(res, 400, 'invalid', 'Invalid rule or reason');
	if (inactive) rules.inactiveToggle = value;
	else rules.stored[name] = value;
	return json(res, 200, { message: 'Stored rule updated' });
}
const mapZones = [
	{ id: '101', number: '987', version: '0', short: 'fallvale', long: 'Autumn Valley', expansion: '-1', bind: '2', combat: '0' },
	{ id: '102', number: '987', version: '1', short: 'fallvale', long: 'Winter Valley', expansion: '2', bind: '0', combat: '1' },
	{ id: '103', number: '10', version: '0', short: 'lostvale', long: 'Lost Valley', expansion: '2', bind: '1', combat: '1' },
	{ id: '201', number: '801', version: '0', short: 'north', long: 'North Gate', expansion: '0', bind: '1', combat: '1' },
	...Array.from({ length: 48 }, (_, i) => ({
		id: String(104 + i), number: String(11 + i), version: '0', short: 'testzone' + i, long: 'Test area ' + i,
		expansion: '3', bind: '0', combat: '1',
	})),
].map(row => ({ min: '1', max: '65', x: '10', y: '20', z: '0', ...row }));
const mapPoints = [
	{ kind: 'spawn', id: '801', version: '0', x: '-42', y: '38', z: '10', heading: '128', label: '5001' },
	{ kind: 'door', id: '802', version: '0', x: '30', y: '-35', z: '-15', heading: '64', label: 'Oak gate' },
	{ kind: 'trap', id: '803', version: '0', x: '50', y: '40', z: '7', heading: '', label: '3' },
	{ kind: 'exit', id: '804', version: '0', x: '-10', y: '-40', z: '2', heading: '0', label: '12' },
	{ kind: 'exit', id: '805', version: '0', x: '999999', y: '999999', z: '0', heading: '0', label: '15' },
];
const mapPaths = [
	{ grid: '71', number: '1', x: '0', y: '0', z: '4', heading: '0', pause: '12', center: '1' },
	{ grid: '71', number: '2', x: '-7', y: '14', z: '5', heading: '64', pause: '3', center: '0' },
	{ grid: '72', number: '1', x: '22', y: '-15', z: '1', heading: '128', pause: '0', center: '0' },
];
function zoneMap(q, res, paths = false) {
	if (q.has('id')) {
		const zone = mapZones.find(row => row.id === q.get('id'));
		if (!zone || zone.id === '103') return err(res, 404, 'missing', 'Zone no longer available.');
		if (paths && q.get('after') === '72:1')
			return json(res, 200, { zone, paths: [{ ...mapPaths[2], number: '2', x: '25' }], more: false });
		if (paths) return json(res, 200, { zone, paths: zone.number === '987' ? mapPaths : [], more: zone.id === '102' });
		return json(res, 200, { zone, points: zone.id === '101' ? mapPoints : [], more: false });
	}
	if (paths) return err(res, 400, 'invalid', 'Select a zone.');
	const term = (q.get('q') || '').toLowerCase();
	const offset = Number(q.get('offset') || 0);
	const flag = (row, key) => !q.get(key) || (row[key] !== '0') === (q.get(key) === '1');
	const rows = mapZones.filter(row => (!term || row.number === term || row.short.toLowerCase().includes(term) ||
		row.long.toLowerCase().includes(term)) && (!q.get('expansion') || row.expansion === q.get('expansion')) &&
		flag(row, 'bind') && flag(row, 'combat'));
	return json(res, 200, { rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
}
const iconItems = [
	{ id: '3201', name: 'Red trail cap', icon: '701', slots: '1', type: '0' },
	{ id: '3202', name: 'Blue trail cap', icon: '702', slots: '1', type: '0' },
	{ id: '3203', name: 'Amber trail charm', icon: '701', slots: '4194304', type: '7' },
	...Array.from({ length: 48 }, (_, i) => ({
		id: String(3204 + i), name: 'Test bead ' + (i + 1), icon: '800', slots: '4', type: '1',
	})),
	{ id: '3252', name: 'Left quartz', icon: '901', slots: '2', type: '255' },
	{ id: '3253', name: 'Right quartz', icon: '902', slots: '16', type: '255' },
	{ id: '3254', name: 'Paired quartz', icon: '903', slots: '18', type: '255' },
];
function listIconIndex(q, res) {
	const term = q.get('q') || '';
	if (Buffer.byteLength(term) > 80 || /[\x00-\x1f\x7f]/.test(term)) return err(res, 400, 'invalid', 'Check item name.');
	const unique = new Map();
	for (const { id, name, icon, slots, type } of iconItems) {
		if (id === term || name.toLowerCase().includes(term.toLowerCase())) unique.set([icon, slots, type].join(','), { icon, slots, type });
	}
	const rows = [...unique.values()].sort((a, b) => a.icon - b.icon || a.slots - b.slots || a.type - b.type);
	return json(res, 200, { rows, more: false });
}
function listIconItems(q, res) {
	const term = (q.get('q') || '').toLowerCase();
	const slot = q.get('slot'), type = q.get('type'), icon = q.get('icon');
	const offset = Number(q.get('offset') || 0);
	const valid = (value, limit) => !value || (/^\d+$/.test(value) && Number(value) <= limit);
	if (Buffer.byteLength(term) > 80 || !valid(slot, 22) || !valid(type, 255) || !valid(icon, 2147483647) ||
		!Number.isSafeInteger(offset) || offset < 0) return err(res, 400, 'invalid', 'Check item filters.');
	const rows = iconItems.filter(row => (!term || row.id === term || row.name.toLowerCase().includes(term)) &&
		(!slot || (Number(row.slots) & (1 << Number(slot)))) && (!type || row.type === type) && (!icon || row.icon === icon));
	return json(res, 200, { rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
}
// Synthetic wire bytes for download tests, not game assets.
const clientFiles = new Map([
	['spells', ['spells_us.txt', '6501^Cedar ward^^7\r\n']],
	['skills', ['SkillCaps.txt', '1^2^3^15\r\n1^2^4^20\r\n']],
	['basedata', ['BaseData.txt', '1^2^3^4^5^6^7^8^9^10\r\n']],
	['dbstring', ['dbstr_us.txt', '91^6^Café lantern^0\r\n']],
]);
function downloadClientFile(q, res) {
	const file = clientFiles.get(q.get('type'));
	if (!file) return err(res, 400, 'invalid', 'Unknown client file.');
	const [name, bytes] = file;
	res.writeHead(200, { ...HDR, 'Content-Type': 'text/plain; charset=utf-8',
		'Content-Disposition': 'attachment; filename="' + name + '"', 'Content-Length': Buffer.byteLength(bytes) });
	return res.end(bytes);
}
const questStateBase = {
	account: '', character: '', npc: '', bot: '', zone: '', instance: '',
	scope: 'global', state: 'permanent', expires: '', bytes: '6',
};
const createdValues = new Map();
let nextBucketId = 1000;
let gateValue = 'closed';
const questStateRows = {
	player: [
		{ id: '1', key: 'gate%_open', character: '41', scope: 'character', state: 'expiring', expires: '2000000000', bytes: '124' },
		{ id: '2', key: 'gate%_closed', character: '42', scope: 'character', state: 'expired', expires: '1765000000' },
		{ id: '3', key: 'gate%_shared', account: '33', scope: 'account' },
		{ id: '4', key: 'gateXXopen', character: '42', scope: 'character' },
		...Array.from({ length: 47 }, (_, i) => ({ id: String(i + 5), key: 'chapter_' + (i + 1) })),
	],
	runtime: [
		{ id: '52', key: 'instance_access', instance: '15', zone: '3', scope: 'composite' },
		{ id: '54', key: 'quest_gate' },
	],
	globals: [{ id: '53', key: 'legacy_event', npc: '721', scope: 'npc', state: 'expired', expires: '0' }],
};
function listQuestState(q, res) {
	const rows = questStateRows[q.get('mode')];
	const offset = Number(q.get('offset') || 0);
	const scope = q.get('scope'), state = q.get('state'), key = q.get('q') || '';
	if (!Array.isArray(rows) || !Number.isSafeInteger(offset) || offset < 0)
		return err(res, 400, 'invalid', 'Check the quest state filters.');
	const all = rows.map(row => ({ ...questStateBase, ...row }));
	const matches = all.filter(row =>
		row.key.includes(key) && (!scope || row.scope === scope) &&
		(!state || (state === 'active' ? row.state !== 'expired' : state === row.state)));
	const count = test => String(all.filter(test).length);
	const summary = {
		total: String(all.length),
		global: count(r => r.scope === 'global'),
		active: count(r => r.state !== 'expired'),
		expired: count(r => r.state === 'expired'),
		expiring: count(r => r.state === 'expiring'),
	};
	return json(res, 200, { rows: matches.slice(offset, offset + 50), more: matches.length > offset + 50, summary });
}
const currencyHolders = [
	{ character: '41', name: 'Finch', state: 'active', amount: '10000' },
	{ character: '43', name: 'Starling', state: 'deleted', amount: '9500' },
	{ character: '44', name: '', state: 'missing', amount: '9000' },
	...Array.from({ length: 48 }, (_, i) => ({
		character: String(101 + i), name: 'Holder' + (i + 1), state: 'active', amount: String(48 - i),
	})),
];
function currencyTotals() {
	return {
		total: String(currencyHolders.length),
		held: String(currencyHolders.reduce((sum, row) => sum + BigInt(row.amount), 0n)),
	};
}
function listCurrencyBalances(q, res) {
	if (q.get('currency') !== '91') return err(res, 404, 'missing', 'Unknown currency.');
	const filter = (q.get('q') || '').toLowerCase();
	const offset = Number(q.get('offset') || 0);
	const rows = currencyHolders.filter(row => row.character === filter || row.name.toLowerCase().includes(filter))
		.sort((a, b) => Number(b.amount) - Number(a.amount) || Number(a.character) - Number(b.character));
	return json(res, 200, {
		currency: '91', ...currencyTotals(), matched: String(rows.length),
		rows: rows.slice(offset, offset + 50),
	});
}
const adjustments = [{
	id: '7000', character: '41', name: 'Finch', operation: 'add', amount: '10', before: '9990', after: '10000',
	state: 'applied', reason: 'Fixture award', actor: 'dev1', at: '1765000000', expires: '1765086400',
}];
const queuedAdjustments = new Map();
function currencyAccount(q, res) {
	const character = q.get('character')?.toLowerCase();
	const row = currencyHolders.find(r => r.state === 'active' && (r.character === character || r.name.toLowerCase() === character));
	if (q.get('currency') !== '91' || !row) return err(res, 404, 'missing', 'No active character found.');
	return json(res, 200, { currency: '91', character: row.character, name: row.name, amount: row.amount, item: '503' });
}
function currencyHistory(q, res) {
	if (q.get('currency') !== '91') return err(res, 404, 'missing', 'Unknown currency.');
	const start = Number(q.get('offset') || 0);
	return json(res, 200, { currency: '91', more: adjustments.length > start + 50, rows: adjustments.slice(start, start + 50) });
}
function queueAdjustment(body, res) {
	const { currency, character, item, name, expected, operation, amount, reason, request } = body;
	if (currency !== '91' || item !== '503' || !['add', 'subtract', 'set'].includes(operation) ||
		typeof amount !== 'string' || !/^(0|[1-9]\d{0,9})$/.test(amount) || Number(amount) > 4294967295 ||
		typeof reason !== 'string' || Buffer.byteLength(reason.trim()) < 8 || Buffer.byteLength(reason.trim()) > 240 || /[\x00-\x1f\x7f]/.test(reason) ||
		!/^[a-f0-9]{8}-[a-f0-9]{4}-4[a-f0-9]{3}-[89ab][a-f0-9]{3}-[a-f0-9]{12}$/.test(request))
		return err(res, 400, 'invalid', 'Check adjustment inputs.');
	const previous = queuedAdjustments.get(request);
	if (previous) return isDeepStrictEqual(previous.body, body) ? json(res, 200, previous.result)
		: err(res, 409, 'conflict', 'Request already used.');
	const holder = currencyHolders.find(r => r.character === character && r.state === 'active');
	// Simulate an in-game award between lookup and confirmation.
	if (holder?.character === '41' && holder.amount === '10000') holder.amount = '10010';
	if (!holder || holder.name !== name || expected !== holder.amount ||
		adjustments.some(row => row.character === character && row.state === 'pending'))
		return err(res, 409, 'conflict', 'Balance changed or another request is pending.');
	const next = operation === 'set' ? Number(amount) : Number(expected) + (operation === 'add' ? 1 : -1) * Number(amount);
	if (next < 0 || next > 4294967295 || next === Number(expected)) return err(res, 400, 'invalid', 'Invalid result.');
	const now = Math.floor(Date.now() / 1000);
	const result = { id: String(Number(adjustments[0].id) + 1), state: 'pending' };
	adjustments.unshift({ ...result, character, name, operation, amount, before: expected, after: String(next),
		reason, actor: me.name, at: String(now), expires: String(now + 86400) });
	queuedAdjustments.set(request, { body, result });
	// Commit the first accepted request, then lose its response. Repeating
	// the identical request above must return the single stored receipt.
	if (result.id === '7001') return err(res, 503, 'unavailable', 'Queue acknowledgement unavailable.');
	return json(res, 200, result);
}
function previewCurrencyReplacement(q, res) {
	const currency = q.get('currency'), target = q.get('target');
	if (currency !== '91' || !['92', '93'].includes(target))
		return err(res, 404, 'missing', 'Unknown replacement.');
	const { character, amount } = currencyHolders[0];
	const { total, held } = currencyTotals();
	const examples = target === '92' && amount !== '0'
		? [{ character, source: amount, target: '4294967295', combined: String(BigInt(amount) + 4294967295n) }]
		: [];
	return json(res, 200, {
		currency, target, item: target === '92' ? '505' : '506', npcs: '2', tasks: '3',
		balances: total, held,
		collisions: target === '92' ? '4' : '0', overflow: String(examples.length), examples,
	});
}
const storageRows = {
	currency: [],
	inventory: Array.from({ length: 51 }, (_, i) => ({
		slot: String(i), item: String(9100 + i), name: ({ 0: 'Winter cap', 1: '', 50: 'Trail boots' })[i] ?? 'Tin ring',
		charges: '1', augments: i === 0 ? '301,0,302,0,0,0' : '0,0,0,0,0,0',
	})),
	snapshots: [{ time: '1765000000', slot: '2', item: '9201', name: 'Copper mask', charges: '3', augments: '311' }],
	keyring: [{ id: '22', item: '9301', name: 'Garden key' }],
	parcels: [{ id: '23', slot: '1', item: '9401', name: 'Canvas bag', quantity: '1', sent: '1765000000', augments: '' }],
	contents: [{ parcel: '23', slot: '0', item: '9501', name: 'Amber bead', quantity: '4', augments: '312' }],
	mail: [{ id: '9601', time: '1765000000', status: '1' }],
	completed: [{ achievement: '91', name: 'Peak survey', version: '4', completed: '1765000000' }],
	progress: [{ achievement: '92', name: 'Ore collector', version: '3', type: '1', sequence: '2', component: '7',
		count: '9007199254740993', completed: '1', updated: '1765000000' }],
	rewards: [{ achievement: '91', name: 'Peak survey', reward: '9007199254740995', status: '2', attempts: '2',
		granted: '0', attempted: '1765000000' }],
	selections: [{ achievement: '93', name: 'Harbor explorer', set: '71', option: '3', status: '3', attempts: '1',
		claimed: '1765000000', attempted: '1765000010' }],
	pending: [{ id: '9007199254740997', achievement: '94', name: '', version: '1', operation: '1', type: '1',
		component: '8', value: '100', status: '0', attempts: '0', created: '1765000000', attempted: '0' }],
	mercs: [{ id: '81', slot: '0', mercenary: 'Alder', template: '8301', suspended: '1', timer: '53000',
		stance: '2', hp: '4101', mana: '3022', endurance: '1934' }],
	'merc-models': [{ id: '81', mercenary: 'Alder', gender: '0', size: '5.5', face: '4', hair: '2', hairColor: '1',
		eye1: '3', eye2: '2', beard: '0', beardColor: '1', heritage: '2', tattoo: '12', details: '13' }],
	'merc-buffs': [
		{ id: '141', merc: '81', mercenary: 'Alder', spell: '6501', spellName: 'Cedar ward', meleeRune: '23', dotRune: '-7', level: '55', ticks: '37',
			duration: '3', persistent: '1', poison: '0', disease: '0', curse: '0', corruption: '0' },
		{ id: '142', merc: '81', mercenary: 'Alder', spell: '6502', spellName: '', level: '51', ticks: '12',
			duration: '1', persistent: '0', poison: '7', disease: '4', curse: '2', corruption: '1' },
	],
};
function listStorage(q, res) {
	const character = q.get('character')?.toLowerCase();
	const mode = q.get('mode');
	const offset = Number(q.get('offset') || 0);
	if (mode === 'merc-directory') {
		const needle = (q.get('q') || '').toLowerCase();
		const state = q.get('state') || '';
		const rows = Array.from({ length: 31 }, (_, i) => ({
			...storageRows.mercs[0], id: String(81 + i), mercenary: i ? 'Briar' + i : 'Alder',
			suspended: i ? '0' : '1', suspendedTime: i ? '0' : '1700000000', owner: String(41 + i),
			ownerName: i ? '' : 'Finch', ownerState: i === 1 ? 'deleted' : i ? 'missing' : 'active', buffs: i ? '0' : '2',
		})).filter(r => (!state || state === (r.suspended === '1' ? 'suspended' : 'active')) &&
			(r.mercenary.toLowerCase().includes(needle) || r.ownerName.toLowerCase().includes(needle) || [r.id, r.owner].includes(needle)));
		return json(res, 200, { rows: rows.slice(offset, offset + 30), total: rows.length, more: rows.length > offset + 30 });
	}
	if (!Object.hasOwn(storageRows, mode) || !Number.isSafeInteger(offset) || offset < 0)
		return err(res, 400, 'invalid', 'Check the storage selection.');
	if (character === '42' || character === 'wren') {
		const rows = mode === 'inventory' && !offset
			? [{ slot: '1', item: '9701', name: 'Silver chain', charges: '1', augments: '' }] : [];
		return json(res, 200, { id: '42', name: 'Wren', rows, more: false });
	}
	if (mode === 'currency' || (character !== '41' && character !== 'finch')) {
		const holder = currencyHolders.find(row => row.state === 'active' &&
			(row.character === character || row.name.toLowerCase() === character));
		if (!holder) return err(res, 404, 'missing', 'Character not found.');
		const rows = mode === 'currency' && !offset ? [{ currency: '91', amount: holder.amount }] : [];
		return json(res, 200, { id: holder.character, name: holder.name, rows, more: false });
	}
	const rows = storageRows[mode];
	return json(res, 200, { id: '41', name: 'Finch', rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
}
const crashRows = [
	{ id: '801', at: '1765000000', node: 'mock', process: 'zonehost-1', kind: 'crash', pid: '451', exitCode: '', signal: '11',
		zone: 'qeynos', release: 'a'.repeat(40), revision: '0', state: 'open', actor: '', reason: '', changedAt: '' },
	{ id: '800', at: '1764900000', node: 'mock', process: 'world', kind: 'give_up', pid: '402', exitCode: '1', signal: '',
		zone: '', release: 'a'.repeat(40), revision: '51', state: 'resolved', actor: 'dev1', reason: 'Restart confirmed', changedAt: '1764900060' },
];
const stackKey = 'f'.repeat(64);
const stackRows = [
	{ id: '990', at: '1765000020', node: 'mock', process: 'zonehost-1', kind: 'crash', pid: '451', exitCode: '', signal: '11',
		zone: 'qeynos', release: 'a'.repeat(40), revision: '0', state: 'open', actor: '', reason: '', changedAt: '' },
	{ id: '989', at: '1764900020', node: 'mock', process: 'zonehost-1', kind: 'crash', pid: '452', exitCode: '', signal: '11',
		zone: 'qeynos', release: 'b'.repeat(40), revision: '1', state: 'resolved', actor: 'dev1', reason: 'Earlier review', changedAt: '1764900060' },
];
// Include a build sharing the main release prefix, an unknown release and
// enough older groups to exercise independent release pagination.
for (let i = 0; i < 50; i++) {
	crashRows.push({ ...crashRows[0], id: String(799 - i), process: 'fixture-' + i, at: String(1764800000 - i),
		release: i === 0 ? '' : i === 1 ? 'a'.repeat(40) + '-dev-test' : i.toString(16).padStart(40, '0') });
}
const crashDecisions = new Map([
	...crashRows.map(row => [row.id, []]),
	['800', Array.from({ length: 51 }, (_, i) => ({
		revision: String(51 - i), state: i % 2 ? 'open' : 'resolved', actor: 'dev1',
		reason: i ? 'World review ' + (51 - i) : 'Restart confirmed', changedAt: String(1764900060 - i),
	}))],
]);
function recordDecision(row, state, actor, reason, changedAt) {
	const decision = { revision: String(Number(row.revision) + 1), state, actor, reason, changedAt: String(changedAt) };
	crashDecisions.get(row.id).unshift(decision);
	Object.assign(row, decision);
}
function listCrashes(q, res) {
	if (q.has('report')) {
		return json(res, 200, q.get('report') === '800'
			? { available: true, text: 'synthetic local crash report\nframe.cpp:42\n', truncated: false }
			: { available: false });
	}
	const term = (q.get('q') || '').toLowerCase();
	const state = q.get('state');
	const offset = Number(q.get('offset') || 0);
	if (q.has('history')) {
		const rows = crashDecisions.get(q.get('history'));
		if (!rows) return err(res, 404, 'missing', 'Crash unavailable.');
		return json(res, 200, { rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
	}
	if (q.get('group') === 'stack') {
		return json(res, 200, { rows: [{ stack: stackKey, total: '2', open: String(stackRows.filter(row => row.state === 'open').length),
			resolved: String(stackRows.filter(row => row.state === 'resolved').length), firstAt: stackRows[1].at, lastAt: stackRows[0].at }], more: false });
	}
	if (q.get('exact_stack') === stackKey) {
		return json(res, 200, { stack: stackKey, rows: stackRows.slice(offset, offset + 50), more: false });
	}
	if (q.get('group') === 'release') {
		const groups = new Map();
		for (const { release, state, at } of crashRows) {
			const group = groups.get(release) ?? { release, total: '0', open: '0', resolved: '0', firstAt: at, lastAt: at };
			group.total = String(Number(group.total) + 1);
			group[state] = String(Number(group[state]) + 1);
			group.firstAt = at;
			groups.set(release, group);
		}
		const rows = [...groups.values()];
		return json(res, 200, { rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
	}
	const rows = crashRows.filter(row => (!q.has('exact_release') || (row.release || 'unknown') === q.get('exact_release')) &&
		row.release.startsWith(q.get('release') || '') && row.process.toLowerCase().includes(term) && (!state || state === row.state));
	return json(res, 200, { rows: rows.slice(offset, offset + 50), more: rows.length > offset + 50 });
}
function triageCrash({ before, action, reason, stack }, res) {
	if (action === 'resolve_stack' || action === 'reopen_stack') {
		if (stackKey !== stack || !Array.isArray(before) || !isDeepStrictEqual(before, stackRows) ||
			typeof reason !== 'string' || !reason.trim()) return err(res, 409, 'conflict', 'Refresh the stack group.');
		const target = action === 'resolve_stack' ? 'open' : 'resolved';
		for (const row of stackRows) {
			if (row.state !== target) continue;
			row.revision = String(Number(row.revision) + 1);
			row.state = action === 'resolve_stack' ? 'resolved' : 'open';
			row.actor = me.name;
			row.reason = reason;
			row.changedAt = String(1765000020 + Number(row.revision));
		}
		return json(res, 200, { message: 'Crash stack review recorded.' });
	}
	const row = crashRows.find(r => r.id === before?.id);
	if (typeof reason !== 'string' || !reason.trim() || !['resolve', 'reopen'].includes(action))
		return err(res, 400, 'invalid', 'Check the crash action and reason.');
	// Another operator resolved and reopened this crash since the first read.
	if (row?.id === '801' && row.revision === '0') {
		recordDecision(row, 'resolved', 'dev1', 'Restart verified', 1765000005);
		recordDecision(row, 'open', 'dev1', 'Reopened for review', 1765000010);
	}
	if (!row || !isDeepStrictEqual(before, row) || (action === 'resolve') !== (row.state === 'open'))
		return err(res, 409, 'conflict', 'Refresh the crash.');
	recordDecision(row, action === 'resolve' ? 'resolved' : 'open', me.name, reason, 1765000020 + Number(row.revision));
	return json(res, 200, { message: 'Crash review recorded.' });
}
const chatOwners = [
	{ id: '41', name: 'Finch' }, { id: '42', name: 'Wren' },
	...Array.from({ length: 51 }, (_, i) => ({
		id: String(100 + i), name: 'Gull' + String.fromCharCode(97 + Math.floor(i / 26), 97 + i % 26),
	})),
];
const chatRows = {
	channels: [
		{ id: '1', name: 'Gathering', owner: '*System*', minstatus: '0', protected: false },
		{ id: '2', name: 'Guides', owner: 'Finch', minstatus: '80', protected: true },
		{ id: '3', name: 'Birdwatchers', owner: 'Finch', minstatus: '0', protected: false },
		{ id: '4', name: 'Abandoned', owner: 'Lostowner', minstatus: '0', protected: false },
		{ id: '5', name: 'Echoes', owner: '*System*', minstatus: '0', protected: false },
		{ id: '6', name: 'ECHOES', owner: '*System*', minstatus: '0', protected: false },
		{ id: '7', name: 'Townhall', owner: '*System*', minstatus: '0', protected: false },
	],
	reserved: [{ id: '1', name: 'Announcements' }, { id: '2', name: 'TOWNHALL' },
		{ id: '3', name: 'Council' }, { id: '4', name: 'COUNCIL' }],
	saylinks: [{ id: '1', phrase: 'Take the north path' }, { id: '2', phrase: 'Ask the guard' }, { id: '3', phrase: 'Ask the guard' }],
};
let nextChatId = 8;
function sqlLike(value, pattern) {
	const chars = Array.from(String(value).toLowerCase());
	let prev = new Uint8Array(chars.length + 1);
	prev[0] = 1;
	for (const c of pattern.toLowerCase()) {
		const curr = new Uint8Array(chars.length + 1);
		if (c === '%') curr[0] = prev[0];
		for (let i = 1; i <= chars.length; i++) curr[i] = c === '%'
			? prev[i] | curr[i - 1]
			: prev[i - 1] & (c === '_' || c === chars[i - 1]);
		prev = curr;
	}
	return prev[chars.length] === 1;
}
function listChat(q, res) {
	if (q.has('exactId')) {
		const mode = q.get('mode');
		const exactId = q.get('exactId');
		if (!['channels', 'reserved', 'saylinks'].includes(mode) ||
			!/^[1-9]\d{0,9}$/.test(exactId) || Number(exactId) > 0xffffffff ||
			q.get('q') || q.get('filter') || !['0', null, ''].includes(q.get('offset')))
			return err(res, 400, 'invalid', 'Check the chat search.');
		const matches = chatRows[mode].filter(row => row.id === exactId);
		const rows = mode === 'channels'
			? matches.map(row => ({ ...row, ownerId: chatOwners.find(owner => owner.name === row.owner)?.id || '' }))
			: matches;
		return json(res, 200, { rows, total: String(rows.length), more: false });
	}
	if (q.get('mode') === 'summary') return json(res, 200, {
		channels: String(chatRows.channels.length), secured: String(chatRows.channels.filter(row => row.protected).length),
		system: String(chatRows.channels.filter(row => row.owner === '*System*').length),
		reserved: String(chatRows.reserved.length), saylinks: String(chatRows.saylinks.length),
	});
	const mode = q.get('mode');
	const rows = mode === 'owners' ? chatOwners : chatRows[mode];
	const filter = q.get('filter') || '';
	const text = (q.get('q') || '').toLowerCase();
	const ownerId = row => chatOwners.find(owner => owner.name === row.owner)?.id || '';
	const same = (a, b) => mode === 'saylinks' ? a.phrase === b.phrase : a.name.toLowerCase() === b.name.toLowerCase();
	const filters = {
		secured: row => row.protected, open: row => !row.protected,
		system: row => row.owner === '*System*', player: row => row.owner !== '*System*',
		staff: row => Number(row.minstatus) > 0,
		missing: row => row.owner !== '*System*' && !ownerId(row),
		duplicates: row => rows.some(other => other !== row && same(row, other)),
		conflicts: row => chatRows[mode === 'channels' ? 'reserved' : 'channels'].some(other => same(row, other)),
	};
	if (!Array.isArray(rows) || (mode === 'owners' && (!text.trim() || filter)) ||
		(filter && (!Object.hasOwn(filters, filter) || (mode !== 'channels' && filter !== 'duplicates' &&
			!(mode === 'reserved' && filter === 'conflicts')))))
		return err(res, 400, 'invalid', 'Check the chat search.');
	const offset = Number(q.get('offset') || 0);
	const matches = rows.filter(row => (!filter || filters[filter](row)) &&
		(mode === 'owners'
			? row.id === text || [row.name, row.owner, row.phrase].some(value => value?.toLowerCase().includes(text))
			: [row.id, row.name, row.owner, row.phrase].some(value => value != null && sqlLike(value, `%${text}%`))));
	const page = matches.slice(offset, offset + 50);
	return json(res, 200, { rows: mode === 'channels' ? page.map(row => ({ ...row, ownerId: ownerId(row) })) : page,
		...(mode === 'owners' ? {} : { total: String(matches.length) }), more: matches.length > offset + 50 });
}
function validateChat(q, res) {
	const mode = q.get('mode');
	const name = q.get('name');
	const owner = q.get('owner');
	if (!Object.hasOwn(chatRows, mode) || !name || (mode === 'channels' ? !owner : !!owner))
		return err(res, 400, 'invalid', 'Check the chat draft.');
	if (q.get('id') && !chatRows[mode].some(row => row.id === q.get('id')))
		return err(res, 404, 'missing', 'Chat record not found.');
	const count = table => chatRows[table].filter(row =>
		(table !== mode || row.id !== q.get('id')) &&
		(table === 'saylinks' ? row.phrase === name : row.name.toLowerCase() === name.toLowerCase())).length;
	return json(res, 200, {
		channels: mode === 'saylinks' ? 0 : count('channels'),
		reserved: mode === 'saylinks' ? 0 : count('reserved'),
		saylinks: mode === 'saylinks' ? count('saylinks') : 0,
		ownerValid: mode !== 'channels' || owner === '*System*' || chatOwners.filter(row => row.name === owner).length === 1,
	});
}
function changeChat({ mode, before, after, reason, passwordMode, newPassword, confirmSystemDelete, confirmProtectedDelete }, res) {
	const rows = chatRows[mode];
	const fields = { channels: ['minstatus', 'name', 'owner'], reserved: ['name'], saylinks: ['phrase'] }[mode];
	const channelSave = mode === 'channels' && !!after;
	const passwordValid =
		passwordMode === undefined ? newPassword === undefined :
		passwordMode === 'replace' ? channelSave && typeof newPassword === 'string' &&
			Buffer.byteLength(newPassword, 'utf8') >= 1 && Buffer.byteLength(newPassword, 'utf8') <= 64 &&
			!/[\s\p{Cc}]/u.test(newPassword) && !reason?.includes(newPassword) :
		passwordMode === 'clear' && channelSave && before?.protected === true && newPassword === undefined;
	if (!Array.isArray(rows) || !reason?.trim() || (!before && !after) || !passwordValid ||
		[confirmSystemDelete, confirmProtectedDelete].some(flag =>
			flag !== undefined && (mode !== 'channels' || after !== null || flag !== true)) ||
		(after && (!isDeepStrictEqual(Object.keys(after).sort(), fields) || fields.some(k => typeof after[k] !== 'string'))))
		return err(res, 400, 'invalid', 'Check chat fields');
	// Store only the boolean, never the password.
	const protection = passwordMode === undefined ? {} : { protected: passwordMode === 'replace' };
	if (before === null) {
		rows.push({ id: String(nextChatId++), ...after, ...(mode === 'channels' ? { protected: false } : {}), ...protection });
	} else {
		const index = rows.findIndex(row => row.id === before?.id);
		const row = rows[index];
		// A concurrent owner change makes the first Guides edit stale.
		if (row?.name === 'Guides' && row.owner === 'Finch') row.owner = 'Wren';
		if (!row || !isDeepStrictEqual(row, before) || (mode !== 'channels' && row.protected && !after))
			return err(res, 409, 'conflict', 'Refresh this chat record.',
				row && after && !isDeepStrictEqual(row, before) ? { current: row } : undefined);
		if (mode === 'channels' && after === null) {
			if ((row.owner === '*System*') !== (confirmSystemDelete === true))
				return err(res, 400, 'confirmation', 'Check the system channel deletion confirmation.');
			if ((row.protected === true) !== (confirmProtectedDelete === true))
				return err(res, row.protected ? 409 : 400, 'confirmation', 'Check the protected channel deletion confirmation.');
		}
		if (after === null) rows.splice(index, 1);
		else Object.assign(row, after, protection);
	}
	return json(res, 200, { message: 'Chat change recorded.' });
}
const petitionTime = () => Math.floor(Date.now() / 1000);
const supportStaff = [{ id: '1', name: 'owner1' }, { id: '2', name: 'dev1' }];
const petitions = [
	{ dib: '71', petid: '801', charname: 'Finch', senttime: String(petitionTime() - 172800), petitiontext: 'Missing quest credit', gmtext: 'Verify the hand-in' },
	{ dib: '72', petid: '802', charname: 'Wren', senttime: String(petitionTime() - 300), petitiontext: 'Stuck on a ledge', ischeckedout: '1', checkouts: '1' },
	{ dib: '73', petid: '803', charname: 'Linnet', senttime: String(petitionTime() - 600), petitiontext: 'Lost a shield' },
].map(p => ({ zone: 'qeynos', urgency: '0', ischeckedout: '0', checkouts: '0', revision: '0',
	owner: '', state: 'open', category: '', gmtext: '', ...p }));
const petitionHistory = new Map(petitions.map(p => [p.dib, []]));
function listSupport(q, res) {
	if (q.get('staff') === '1') return json(res, 200, { staff: supportStaff });
	if (q.has('dib')) {
		const row = petitions.find(p => p.dib === q.get('dib'));
		return row ? json(res, 200, { rows: [row], more: false, history: petitionHistory.get(row.dib) })
			: err(res, 404, 'not_found', 'Petition no longer exists');
	}
	const text = (q.get('q') || '').toLowerCase();
	const state = q.get('state');
	const rows = petitions.filter(p => !text || p.charname.toLowerCase().includes(text) || p.petid === text)
		.filter(p => !state || (state === 'mine' ? p.owner === me.name : state === 'unclaimed' ? !p.owner : p.state === state))
		.map(({ petitiontext, gmtext, ...summary }) => summary);
	return json(res, 200, { rows, more: false });
}
function recordPetition(row, actor, action, reason) {
	row.revision = String(Number(row.revision) + 1);
	petitionHistory.get(row.dib).unshift({ revision: row.revision, actor, action, reason, owner: row.owner, at: String(petitionTime()) });
}
function changeSupport({ before, action, reason, category, assignee }, res) {
	const row = petitions.find(p => p.dib === before?.dib);
	if (!row || !isDeepStrictEqual(row, before) || row.ischeckedout === '1')
		return err(res, 409, 'stale', 'Petition changed or checked out in game');
	if (!reason?.trim() || Buffer.byteLength(reason) > 200 || !['claim', 'release', 'note', 'category', 'wait', 'escalate', 'reopen', 'assign', 'takeover'].includes(action))
		return err(res, 400, 'invalid', 'Invalid action or reason');
	if (action !== 'assign' && assignee !== undefined) return err(res, 400, 'invalid', 'Unexpected assignee');
	if (action === 'claim' && row.dib === '73' && row.revision === '0') {
		// A second operator claimed this one while the detail editor was open.
		row.owner = 'dev1';
		recordPetition(row, row.owner, 'claim', 'Investigating shield');
		return err(res, 409, 'stale', 'Petition changed');
	}
	const otherOwner = !!row.owner && row.owner !== me.name;
	if (action === 'assign') {
		const staff = supportStaff.find(s => s.id === assignee);
		if (otherOwner) return err(res, 409, 'stale', 'Check the petition owner');
		if (!staff || row.owner === staff.name) return err(res, 400, 'invalid', 'Choose a different eligible operator');
		row.owner = staff.name;
	} else if (action === 'takeover') {
		if (!otherOwner) return err(res, 409, 'stale', 'No competing claim');
		row.owner = me.name;
	} else if (action === 'claim') {
		if (row.owner) return err(res, 409, 'stale', 'Petition already claimed');
		row.owner = me.name;
	} else if (row.owner !== me.name) return err(res, 409, 'stale', 'Check the petition owner');
	if (action === 'release') row.owner = '';
	if (action === 'category') {
		if (row.category === category || !['item', 'corpse', 'location', 'quest', 'conduct', 'bug', 'account', 'other'].includes(category))
			return err(res, 400, 'invalid', 'Unknown category');
		row.category = category;
	}
	const state = { wait: 'waiting', escalate: 'escalated', reopen: 'open' }[action];
	if (state === row.state) return err(res, 400, 'invalid', 'State unchanged');
	if (state) row.state = state;
	recordPetition(row, me.name, action, reason);
	return json(res, 200, { message: 'Petition updated' });
}
const logSettings = [
	{ log_category_id: '21', log_category_description: 'Zone transfers', log_to_console: '1', log_to_file: '0', log_to_gmsay: '0', log_to_discord: '0', discord_webhook_id: '0' },
	{ log_category_id: '22', log_category_description: 'Quest progress', log_to_console: '0', log_to_file: '3', log_to_gmsay: '1', log_to_discord: '0', discord_webhook_id: '0' },
];
function changeLogSettings({ before, row, reason }, res) {
	const current = logSettings.find(s => s.log_category_id === before?.log_category_id);
	if (!current || !isDeepStrictEqual(current, before)) return err(res, 409, 'stale', 'Log category changed');
	const outputs = ['log_to_console', 'log_to_file', 'log_to_gmsay', 'log_to_discord'];
	const destination = String(row?.discord_webhook_id ?? '');
	const hook = destination === '0' ? null : ({'1': true, '2': false, '3': false, '4': false}[destination]);
	const routeValid = /^(0|[1-9]\d*)$/.test(destination) && Number(destination) < 300 &&
		(row?.log_to_discord === '0' ? destination === '0' || hook === true : destination !== '0' && hook === true);
	if (!reason?.trim() || !outputs.every(k => ['0', '1', '2'].includes(row?.[k]) || row?.[k] === current[k]) ||
		!routeValid || !isDeepStrictEqual({ ...current, ...Object.fromEntries([...outputs, 'discord_webhook_id'].map(k => [k, row[k]])) }, row))
		return err(res, 400, 'invalid', 'Invalid log category settings');
	Object.assign(current, row);
	return json(res, 200, { message: 'Log category saved' });
}
const eventSettings = [
	{ id: '9', event_name: 'Loot item', event_enabled: '1', retention_days: '60', etl_enabled: '1' },
	{ id: '10', event_name: 'Zone join', event_enabled: '1', retention_days: '7', etl_enabled: '0' },
];
const etlRoutes = { '9': 'player_event_loot_items' };
const playerEvents = [
	{ id: '81', character_id: '12', event_type_id: '10', event_type_name: 'Zone join', zone_id: '5', instance_id: '0', created_at: '1791204300' },
	{ id: '80', character_id: '11', event_type_id: '9', event_type_name: 'Loot item', zone_id: '4', instance_id: '3', created_at: '1791203700' },
	{ id: '79', character_id: '11', event_type_id: '9', event_type_name: 'Loot item', zone_id: '4', instance_id: '1', created_at: '1791103700' },
];
function listPlayerEvents(q, res) {
	if (q.get('action') === 'settings') return json(res, 200, { rows: eventSettings, etlRoutes, more: false });
	const offset = Number(q.get('offset') || 0);
	const matches = playerEvents.filter(r =>
		r.event_type_name.toLowerCase().includes((q.get('q') || '').toLowerCase()) &&
		['character_id', 'event_type_id', 'zone_id'].every(k => !q.get(k) || r[k] === q.get(k)) &&
		(!q.get('from') || Number(r.created_at) >= Number(q.get('from'))) &&
		(!q.get('to') || Number(r.created_at) <= Number(q.get('to'))));
	return json(res, 200, { rows: matches.slice(offset, offset + 50), more: matches.length > offset + 50 });
}
function changeEventSettings({ before, row, reason }, res) {
	const current = eventSettings.find(s => s.id === before?.id);
	if (!current || !isDeepStrictEqual(current, before)) return err(res, 409, 'stale', 'Event settings changed');
	if (!reason?.trim() || !['0', '1'].includes(row?.event_enabled) || typeof row.retention_days !== 'string' ||
		!/^\d+$/.test(row.retention_days) || Number(row.retention_days) > 3650 ||
		!['0', '1'].includes(row.etl_enabled) || (row.etl_enabled !== current.etl_enabled && !Object.hasOwn(etlRoutes, current.id)) ||
		!isDeepStrictEqual({ ...current, event_enabled: row.event_enabled, retention_days: row.retention_days, etl_enabled: row.etl_enabled }, row))
		return err(res, 400, 'invalid', 'Invalid event settings');
	Object.assign(current, row);
	return json(res, 200, { message: 'Event settings saved' });
}
const motd = { id: 27, stored: 'Stored greeting', available: true, rule: 'Welcome from the rule', variable: 'Cached greeting' };
const reloadTypes = [{ id: 7, name: 'Data Buckets Cache' }, { id: 13, name: 'Logs' }, { id: 17, name: 'NPC Emotes' }, { id: 18, name: 'NPC Spells' },
	{ id: 24, name: 'Rules' }, { id: 28, name: 'Titles' }];
let banned = false;
let draining = false;
let worldLocked = false;
const zone = {zone: 'qeynos', zone_id: 1, instance_id: 0, port: 7000, players: 2, weight: 1, backup: '2'};
const releases = ['a'.repeat(40), 'b'.repeat(40)];
let sourceBranch = 'main';
const sourceSha = 'c'.repeat(40);
const sourceBranchNames = ['main', 'feature/parity-test'];
const sourceBranchChanges = [];
let sourceBuildJob = null;
let run;
function route(m, p, q, body, auth, res) {
	if (!['POST auth/login', 'POST auth/totp', 'GET health'].includes(`${m} ${p}`) && auth !== 'Bearer tok1') return err(res, 401, 'not_logged_in', 'log in');
	switch (`${m} ${p}`) {
	case 'GET titles':
	case 'GET flags': return listDefinitions(p, q, res);
	case 'POST titles':
	case 'POST flags': return changeDefinition(p, body, res);
	case 'GET health': return json(res, 200, { ok: true, build: 'walk1' });
	case 'POST auth/login': return body.password === 'pw' ? json(res, 200, { stage: 'totp', ticket: 't1' }) : err(res, 401, 'bad_login', 'wrong name or password');
	case 'POST auth/totp': return body.code === '123456' ? json(res, 200, { token: 'tok1', expires: 1765690000, admin: me, role: 'owner', must_change_password: false }) : err(res, 401, 'bad_code', 'wrong code');
	case 'GET auth/me': return json(res, 200, { ...me, account: { id: 1, name: 'owner1', role: 'owner', grants: [], disabled: false, must_change_password: false, totp_enrolled: true, locked_until: null, created_at: 1765000000, created_by: 'cli', last_login_at: 1765600000 }, recovery_codes_left: 8 });
	case 'POST auth/logout': setTimeout(() => wsClients.forEach((c) => c.close(4401)), 0); return json(res, 200, { ok: true });
	case 'POST auth/ws-ticket': return json(res, 200, { ticket: 'w' + Date.now(), expires: 30 });
	case 'GET players': return json(res, 200, {total: 51, rows: [
		{id: 11, name: 'Finch', zone: 4, instance: q.get('offset') === '50' ? 5 : 3, level: 15, state: 'in zone', selection:'10',
			class_id: 1, class_name: 'Warrior', race: 1, race_name: 'Human', guild_id: 0, guild_name: '',
			client_version: 7, client_name: 'RoF2'},
		{id: 12, name: 'Wren', zone: 4, instance: 2, level: 7, state: 'zoning', selection:''}
	]});
	case 'POST players/action': return body.selection === '10' && body.id === 11 && body.action === 'kick'
		? json(res, 200, {message:'Applied'}) : err(res, 409, 'stale', 'Refresh the roster');
	case 'GET rule-catalog': {
		const rows = [
			{id: '1', name: 'Zone:First', type: 'int', value: '9', notes: 'Original value', notesHidden: false},
			{id: '2', name: 'Zone:Toggle', type: 'bool', value: rules.inactiveToggle, notes: 'Alternate rule fixture', notesHidden: false}
		].filter(row => (!q.get('set') || row.id === q.get('set')) &&
			(row.name + ' ' + row.notes).toLowerCase().includes((q.get('q') || '').toLowerCase()));
		return json(res, 200, { sets: ['1', '2'], rows, more: false });
	}
	case 'GET rules': return json(res, 200, rules);
	case 'POST rules': return changeRule(body, res);
	case 'GET configuration': return json(res, 200, {
		locked: true, worldAddressSet: true, localAddressSet: false, maxClients: -1, telnet: false, worldHttp: true, zoneLow: 7301, zoneHigh: 7499,
		defaultStatus: 0, autoUpdates: false, migrateAtBoot: true, migrationBatch: 250, reloadHistory: 73,
	});
	case 'GET webhooks': return json(res, 200, { rows: [
		{ id: '1', configured: true, deleted: false, missing: false, inRange: true, categories: ['14', '27'], events: ['36'] },
		{ id: '2', configured: false, deleted: false, missing: false, inRange: true, categories: [], events: [] },
		{ id: '3', configured: true, deleted: true, missing: false, inRange: true, categories: ['52'], events: [] },
		{ id: '4', configured: false, deleted: false, missing: true, inRange: true, categories: [], events: ['41'] },
		{ id: '9000', configured: true, deleted: false, missing: false, inRange: false, categories: [], events: [] },
	] });
	case 'GET zone-map': return zoneMap(q, res);
	case 'GET zone-paths': return zoneMap(q, res, true);
	case 'GET item-models': return json(res, 200, { models: q.get('q') === 'trail' && q.get('slot') === '0' && q.get('type') === '0' ? ['42'] : [] });
	case 'GET item-icons': return listIconItems(q, res);
	case 'GET item-icon-index': return listIconIndex(q, res);
	case 'GET client-file-columns': return json(res, 200, {
		spells: ['id', 'name', 'buffduration'], dbstring: ['id', 'type', 'value'],
	});
	case 'GET client-files': return downloadClientFile(q, res);
	case 'POST quest-state/create': {
		const fields = ['expires', 'key', 'npc', 'reason', 'value'];
		const uint = v => /^(0|[1-9]\d*)$/.test(v) && Number(v) <= 4294967295;
		if (!body || Object.keys(body).sort().join() !== fields.join() || fields.some(f => typeof body[f] !== 'string'))
			return err(res, 400, 'invalid', 'Check the bucket fields.');
		const { value, npc, expires, reason } = body, key = body.key.trim();
		if (!key || Buffer.byteLength(key) > 100 || /[\p{Cc}.]/u.test(key) || Buffer.byteLength(value) > 16384 ||
			!uint(npc) || !uint(expires) || (expires !== '0' && Number(expires) * 1000 <= Date.now()) || !reason.trim())
			return err(res, 400, 'invalid', 'Check the bucket fields.');
		if (questStateRows.runtime.some(r => r.key === key && (r.npc || '0') === npc))
			return err(res, 409, 'conflict', 'Bucket already exists.');
		const id = String(nextBucketId++);
		createdValues.set(id, value);
		questStateRows.runtime.push({
			id, key, npc: npc === '0' ? '' : npc, scope: npc === '0' ? 'global' : 'npc',
			state: expires === '0' ? 'permanent' : 'expiring', expires: expires === '0' ? '' : expires,
			bytes: String(Buffer.byteLength(value)),
		});
		return json(res, 200, { id });
	}
	case 'POST quest-state/value': {
		const found = ['player', 'runtime'].includes(body?.mode) &&
			questStateRows[body.mode].some(r => r.id === body.row?.id && r.key === body.row.key);
		if (!found) return err(res, 404, 'not_found', 'Row not found.');
		const fixture = body.mode === 'runtime' && body.row.id === '54';
		const sample = { label: '<badge>  sample', comparison: '2', value: 'synthetic' };
		return json(res, 200, {
			value: createdValues.get(body.row.id) ?? (fixture ? gateValue : '<example>'),
			usage: fixture ? {
				merchantlist: { total: '7', samples: Array(7).fill(sample) },
				spell_buckets: { total: '0', samples: [] },
				bot_spells_entries: { total: '1', samples: [{ label: 'bot sample', comparison: '10', value: '3' }] },
			} : null,
		});
	}
	case 'POST quest-state/update': {
		const { mode, row, before, after, reason, expires } = body || {};
		if (mode !== 'runtime' || row?.id !== '54' || row.key !== 'quest_gate')
			return err(res, 404, 'not_found', 'Row not found.');
		if (before !== gateValue) return err(res, 409, 'conflict', 'Value changed since inspection.');
		if (!questStateRows.runtime.some(r => r.id === '54'))
			return err(res, 409, 'conflict', 'Row is gone.');
		if ('confirmDelete' in body) {
			if (body.confirmDelete !== true || Object.keys(body).length !== (body.allowReferencedKey ? 6 : 5) ||
				'after' in body || 'expires' in body || typeof reason !== 'string' || !reason.trim())
				return err(res, 400, 'invalid', 'Check the confirmation and reason.');
			if (body.allowReferencedKey !== true)
				return err(res, 409, 'referenced', 'Key is referenced by content records.',
					{ counts: { merchantlist: 1, spell_buckets: 2, bot_spells_entries: 0 } });
			questStateRows.runtime.splice(questStateRows.runtime.findIndex(r => r.id === '54'), 1);
			return json(res, 200, { ok: true });
		}
		const expiryOk = expires === undefined || (typeof expires === 'string' &&
			/^(0|[1-9]\d{0,9})$/.test(expires) && Number(expires) <= 4294967295 &&
			(expires === '0' || Number(expires) * 1000 > Date.now()));
		if (!expiryOk || typeof after !== 'string' || (after === before ? expires === undefined : !after) ||
			Buffer.byteLength(after) > 16384 || typeof reason !== 'string' || !reason.trim())
			return err(res, 400, 'invalid', 'Check the value, expiry and reason.');
		const target = questStateRows.runtime.find(r => r.id === '54');
		gateValue = after;
		target.bytes = String(Buffer.byteLength(after));
		if (expires !== undefined) {
			target.expires = expires === '0' ? '' : expires;
			target.state = expires === '0' ? 'permanent' : 'expiring';
		}
		return json(res, 200, { ok: true });
	}
	case 'GET quest-state/spire-history': {
		if (q.get('mode') !== 'player') return json(res, 400, { error: 'player mode only' });
		const older = q.get('before') === '9007199254740993';
		const body = q.get('id') !== '1' ? { rows: [], next: '' } : {
			rows: [{
				id: older ? '9007199254740992' : '9007199254740993',
				at: older ? '2024-06-15T10:00:00Z' : '2024-06-15T11:00:00Z',
				actor: 'system',
				action: older ? 'DATA_BUCKET_CREATE' : 'DATA_BUCKET_UPDATE',
				result: 'ok',
				reason: older ? 'Older legacy entry' : 'Legacy player bucket',
			}],
			next: older ? '' : '9007199254740993',
		};
		return json(res, 200, body);
	}
	case 'GET quest-state/history': {
		const p = new URLSearchParams(q);
		const event = (id, action, reason) =>
			({ id, at: '2026-01-01T00:00:00Z', actor: 'walk', action, result: 'ok', reason });
		let body = { rows: [], next: '' };
		if (p.get('mode') === 'runtime' && p.get('id') === '54') {
			if (!p.get('before'))
				body = { rows: [event('9007199254740993', 'delete', 'walk gate delete')], next: '9007199254740993' };
			else if (p.get('before') === '9007199254740993')
				body = { rows: [event('9007199254740992', 'create', 'synthetic bucket create')], next: '' };
		}
		return json(res, 200, body);
	}
	case 'GET quest-state': return listQuestState(q, res);
	case 'GET currency-balances': return listCurrencyBalances(q, res);
	case 'GET currency-account': return currencyAccount(q, res);
	case 'GET currency-adjustments': return currencyHistory(q, res);
	case 'POST currency-adjustments': return queueAdjustment(body, res);
	case 'GET currency-replacement': return previewCurrencyReplacement(q, res);
	case 'GET storage': return listStorage(q, res);
	case 'GET crashes': return listCrashes(q, res);
	case 'POST crashes': return triageCrash(body, res);
	case 'GET chat/owner-accounts': {
		const text = (q.get('q') || '').trim().toLowerCase();
		const offset = Number(q.get('offset') || 0);
		if (!text || Buffer.byteLength(text) > 64 || /\p{Cc}/u.test(text) || !Number.isSafeInteger(offset) || offset < 0)
			return err(res, 400, 'invalid', 'Check the chat search.');
		const matches = chatOwners.map(row => ({
			...row,
			accountId: row.name === 'Finch' ? '601' : String(700 + Number(row.id)),
			accountName: row.name === 'Finch' ? 'Tidepool' : 'Harbor',
		})).filter(row => row.id === text || row.accountId === text ||
			[row.name, row.accountName].some(value => value.toLowerCase().includes(text)));
		return json(res, 200, { rows: matches.slice(offset, offset + 50), more: matches.length > offset + 50 });
	}
	case 'GET chat': return listChat(q, res);
	case 'GET emote-groups': return emoteGroup(q, res);
	case 'GET npc-search': return npcSearch(q, res);
	case 'GET npc-choices': return npcChoices(q, res);
	case 'GET merchants': return merchantPage(q, res, false);
	case 'GET merchant': return merchantPage(q, res, true);
	case 'GET recipes': return recipePage(q, res, false);
	case 'GET recipe': return recipePage(q, res, true);
	case 'GET tasks': return taskPage(q, res, false);
	case 'GET task': return taskDetail(q, res);
	case 'GET task-choices': return taskPage(q, res, true);
	case 'GET factions': return factionPage(q, res, false);
	case 'GET faction': return factionPage(q, res, true);
	case 'GET loot-tables': return lootPage(q, res, false);
	case 'GET loot-choices': return lootPage(q, res, true);
	case 'GET loot-table': {
		const detail = lootDetail(q.get('id'));
		return detail.loottable ? json(res, 200, detail) : err(res, 404, 'missing', 'No such loot table.');
	}
	case 'GET npc-loot': return npcLoot(q, res);
	case 'GET spawn-npcs': return spawnNpcs(q, res);
	case 'GET spawn-groups': return spawnGroups(q, res);
	case 'GET spawn-status': {
		const status = spawnStatus(q.get('point'), q.get('instance'));
		return status ? json(res, 200, status) : err(res, 404, 'not_found', 'Unknown point or instance.');
	}
	case 'POST spawn-status': return setSpawnStatus(body, res);
	case 'GET aura-directory': {
		const persistent = spell => spell ? (Array.from({ length:12 }, (_, i) => spell['effectid' + (i + 1)]).includes('351') ? '1' : '0') : null;
		const rows = Object.values(ROWS.auras).map(row => {
			const cast = ROWS.spells_new[row.type], effect = ROWS.spells_new[row.spell_id];
			return { ...row, casting_name:cast?.name ?? null, spell_name:effect?.name ?? null,
				npc_name:ROWS.npc_types[row.npc_type]?.name ?? null, new_icon:effect?.new_icon ?? null,
				cast_persistent:persistent(cast), effect_persistent:persistent(effect) };
		});
		return json(res, 200, { rows });
	}
	case 'GET bot-spell-lists': {
		if (q.size) return err(res, 400, 'invalid', 'Bot spell lists take no parameters.');
		const entries = Object.values(ROWS.bot_spells_entries);
		const last = Math.max(0, ...entries.map(entry => +entry.id));
		const items = Object.values(ROWS.npc_spells).filter(row => +row.id >= 3001 && +row.id <= 3016)
			.map(row => ({ ...row, spell_count: String(entries.filter(entry => entry.npc_spells_id === row.id).length) }));
		return json(res, 200, { items, nextId: last === 4294967295 ? '' : String(last + 1) });
	}
	case 'GET npc-spell-lists': return npcSpellPage(q, res, false);
	case 'GET npc-spell-users': return npcSpellPage(q, res, true);
	case 'GET emote-ids': {
		const lines = Object.values(ROWS.npc_emotes);
		const groups = [...lines, ...Object.values(ROWS.npc_types)];
		const next = (max, limit) => max >= limit ? '' : String(max + 1);
		return json(res, 200, {
			id: next(Math.max(0, ...lines.map(row => Number(row.id))), 2147483647),
			emoteid: next(Math.max(0, ...groups.map(row => Number(row.emoteid))), 4294967295),
		});
	}
	case 'GET chat/validate': return validateChat(q, res);
	case 'GET chat/spire-history': {
		const match = q.get('mode') === 'channels' && q.get('id') === '1';
		const before = q.get('before');
		const row = (id, at, reason) => ({ id, at, actor: 'Spire user #9', action: 'CHAT_CHANNEL_UPDATE', result: 'Spire', reason });
		if (match && !before) return json(res, 200, { rows: [row('88', '2026-01-02', 'Spire newer entry')], next: '88' });
		if (match && before === '88') return json(res, 200, { rows: [row('87', '2025-12-31', 'Spire older entry')], next: '' });
		return json(res, 200, { rows: [], next: '' });
	}
	case 'GET chat/history': return json(res, 200, {
		rows: q.get('mode') === 'channels' && q.get('id') === '1' && !q.get('before') ? [
			{ id: '99', at: '2026-01-01', actor: 'Fixture', action: 'chat.channels.update', result: 'ok', reason: 'Reviewed owner' },
		] : [], next: '',
	});
	case 'POST chat': return changeChat(body, res);
	case 'GET support': return listSupport(q, res);
	case 'POST support': return changeSupport(body, res);
	case 'GET log-settings': return json(res, 200, { rows: logSettings });
	case 'POST log-settings': return changeLogSettings(body, res);
	case 'GET player-events': return listPlayerEvents(q, res);
	case 'POST player-events': return changeEventSettings(body, res);
	case 'GET motd': return json(res, 200, { ...motd, effective: motd.rule || motd.variable });
	case 'POST motd':
		if (body.id !== motd.id || body.before !== motd.stored) return err(res, 409, 'stale', 'Stored MOTD changed');
		if (!body.reason?.trim() || typeof body.value !== 'string' || Buffer.byteLength(body.value) > 512)
			return err(res, 400, 'invalid', 'Invalid MOTD or reason');
		motd.stored = motd.variable = body.value;
		return json(res, 200, { message: 'Stored MOTD updated' });
	case 'GET reloads': return json(res, 200, { types: reloadTypes, available: true });
	case 'POST reloads':
		if (!reloadTypes.some(t => t.id === body.id) || !body.reason?.trim()) return err(res, 400, 'invalid', 'Invalid reload or reason');
		return json(res, 200, { message: 'Reload dispatched by world' });
	case 'GET logs': return json(res, 200, {rows:[{id:'7',at:'1765600000',node:'test',process:'zonehost-1',pid:'123',kind:'restart'}],more:false});
	case 'GET accounts': return json(res, 200, {rows:[{id:21,name:'TestPlayer',status:banned?'-2':'0',action:banned?'unban':'ban'},
		{id:22,name:'Staff',status:'250',action:''}],more:false});
	case 'POST accounts/moderate':
		banned = body.action === 'ban';
		return json(res, 200, {message:'Updated'});
	case 'GET cluster/resume': {
		const counters = {accepted: {total: 12}, refused: {total: 4, loading: 3, superseded: 1}};
		return json(res, 200, {at: 1765600000, skipped: 1, total: counters, zones: [{
			zone_server_id: 3, zone: 'qeynos', zone_id: 1, instance_id: 5, since: 1765599800,
			at: 1765599960, received: 1765599961, age_s: 39, counters
		}]});
	}
	case 'GET cluster/restarts': return json(res, 200, restarts);
	case 'POST cluster/restarts': return changeRestart(body, res);
	case 'GET processes': return json(res, 200, { nodes: [
		{node: 'mock', connected: true, compatible: true,
			system: {os: 'Linux', kernel: '6.12.4', cpu_count: 8, uptime_s: 600, arch: 'x86_64'}, metrics_at: Math.floor(Date.now()/1000), processes: [
			{name: 'zonehost-1', kind: 'zonehost', pid: 101, release: 'walk1', state: 'running', uptime_s: 400,
				memory: {cpu_pct: 13, rss_kb: 5120}}
		]}
	]});
	case 'GET cluster': return json(res, 200, {
		at: 1765600000, loaded: true, isolation_hosts: [], placement: [zone], rebalance: {move: null},
		hosts: [{host: '1', node: 'mock', pid: 101, process: 'zonehost-1', connected: true, accepting: !draining, load: 1,
			max_zones: 20, state: draining ? 'draining' : 'up', drain_left_s: 900, zones: [zone]}]
	});
	case 'POST hosts/1/log_level':
		return json(res, 200, {host:'1', category:body.category, level:body.level});
	case 'POST hosts/1/drain':
	case 'POST hosts/1/undrain':
		draining = p.endsWith('/drain');
		return json(res, 200, {host: '1', draining});
	case 'POST zones/qeynos/0/isolate':
	case 'POST zones/qeynos/0/clear':
		zone.isolated = p.endsWith('/isolate');
		return json(res, 200, {zone: zone.zone});
	case 'GET releases': return json(res, 200, {
		current: releases[0], releases: releases.map(release => ({release, local: true}))
	});
	case 'GET source/status': return json(res, 200, {
		configured: true, available: true, detached: false, dirty: false,
		branch: sourceBranch, sha: sourceSha
	});
	case 'GET source/branches': return json(res, 200, {
		configured: true, available: true, detached: false, dirty: false, busy: false,
		branch: sourceBranch, branches: sourceBranchNames
	});
	case 'POST source/branch':
		if (typeof body?.branch !== 'string' || !body.branch || body.branch.length > 255)
			return err(res, 400, 'invalid', 'branch must be a nonempty local branch name');
		if (!sourceBranchNames.includes(body.branch)) return err(res, 409, 'branch_refused', 'not a local branch');
		sourceBranch = body.branch;
		sourceBranchChanges.push(body.branch);
		return json(res, 200, {branch: sourceBranch, selected: true});
	case 'POST source/build': {
		const sha = typeof body?.sha === 'string' ? body.sha : '';
		if (!/^[0-9a-f]{40}$/.test(sha))
			return err(res, 400, 'invalid', 'sha must be a 40-character lowercase hex commit SHA');
		sourceBuildJob = {
			id: 6,
			state: sha === sourceSha ? 'passed' : 'error',
			finished: true,
			output: 'checking clean source and starting unsigned build\n',
			next: 50,
			truncated: false,
			result: sha === sourceSha
				? { sha, awaiting_signing: true }
				: { error: 'HEAD does not match the requested commit' },
		};
		return json(res, 202, { job: 6, state: 'queued' });
	}
	case 'GET jobs/6':
		return sourceBuildJob ? json(res, 200, sourceBuildJob) : err(res, 404, 'not_found', 'no such job');
	case 'GET deploys': return json(res, 200, {deploys: run ? [run] : []});
	case 'GET deploys/1': return json(res, 200, run);
	case 'POST deploys': {
		const plan = {from: body.from, to: body.sha, startable: true, verdict: 'ok', rows: []};
		if (body.dry_run) return json(res, 200, {plan, stage: {ok: true}});
		const current = {phase: 'observe', target: '', state: 'running'};
		run = {id: 1, from: plan.from, to: plan.to, state: 'running', active: true, dry_run: false,
			live: {state: 'running', active: true, paused: false, current, steps: [current]}};
		return json(res, 200, run);
	}
	case 'POST deploys/1/pause':
	case 'POST deploys/1/resume':
		run.live.paused = p.endsWith('/pause');
		return json(res, 200, run.live);
	case 'POST deploys/1/rollback':
	case 'POST deploys/1/commit':
		run.state = run.live.state = p.endsWith('/commit') ? 'committed' : 'rolled_back';
		run.active = run.live.active = false;
		return json(res, 200, run.live);
	case 'GET world-lock': return json(res, 200, {locked:worldLocked});
	case 'POST world-lock':
		if (body.before !== worldLocked) return err(res,409,'conflict','World lock changed.');
		if (body.locked !== !worldLocked || !body.reason?.trim()) return err(res,400,'invalid','Invalid lock request.');
		worldLocked = body.locked;
		return json(res,200,{locked:worldLocked});
	case 'GET status': return json(res, 200, { online_clients: 3, world_uptime_s: 90061, build: 'walk1', spire_running: false, world: { connected: true, since: 1765600000, build: 'walk1' }, zones: [{ id: 1, short_name: 'qeynos', long_name: 'South Qeynos', zone_id: 1, instance: 0, players: 2, port: 7000, booting: false }], feed: { set: 'live', version: 42, on: true, current: true } });
	case 'GET quests': {
		const { body: _body, base_hash: _hash, ...summary } = quest;
		return json(res, 200, { items: [summary, { ...summary, path: 'global/global_player.lua' }], next: null });
	}
	case 'GET quests/file': return json(res, 200, quest);
	case 'POST quests/source':
		if (body.repo === 'broken/repo')
			return json(res, 502, { error: { code: 'bad_gateway', message: 'Fixture refresh failed' } });
		return json(res, 202, { ticket: body.kind === 'definitions' ? 1 : 2 });

	case 'GET quests/source':
		return json(res, 200, {
			items: q.get('ticket') === '1'
				? [{ kind: 'event', scope: '', name: 'event_probe', signature: 'event_probe(e)' }]
				: [{ path: 'remote.lua', body: 'function event_probe(e) end' }]
		});
	case 'POST quests/check': return json(res, 200, { path: q.get('path') ?? body.path, ok: !/bad/.test(body.body), attach: 'npc', problems: /bad/.test(body.body) ? [{ path: quest.path, line: 2, kind: 'syntax', message: "unexpected symbol near 'bad'", error: true }] : [] });
	case 'GET quests/history': return json(res, 200, { path: quest.path, repository: true, items: [{ sha: 'abc1234', author: 'owner1', date: '2026-12-12', subject: 'content v41', changeset: 7 }] });
	case 'GET quests/history/abc1234': return json(res, 200, { sha: 'abc1234', author: 'owner1', date: '2026-12-12', subject: 'content v41', changeset: 7, path: quest.path, body: 'old body\n', diff: '-old\n+new\n' });
	case 'GET changesets': { const all = [cs(9, 'submitted'), cs(8, 'draft'), ...Object.values(sets)]; const st = q.get('state'); return json(res, 200, { items: all.filter((c) => !st || c.state === st).sort((a, b) => b.id - a.id), next: null }); }
	case 'POST changesets': return json(res, 201, newSet(body.title));
	case 'GET changesets/9': return json(res, 200, cs(9, 'submitted'));
	case 'GET changesets/8': return json(res, 200, cs(8, 'draft'));
	case 'PUT changesets/10/rows': if (conflictOnce) { conflictOnce = false; return err(res, 409, 'stale_base', 'stale base'); } return json(res, 200, { ok: true });
	case 'GET content/tables': return json(res, 200, { tables: TABLES });
	case 'GET evolution-options': return json(res, 200, { options: q.get('kind') === 'race'
		? [{id:'1',name:'Human'}, {id:'2',name:'Barbarian'}]
		: [{id:'1',name:'South Qeynos'}, {id:'2',name:'North Qeynos'}] });
	case 'GET next-string-id': {
		const type = q.get('type');
		let id = 1;
		while (ROWS.db_str.some(r => r.type === type && Number(r.id) === id)) id++;
		return json(res, 200, {type, id: String(id)});
	}
	case 'GET expansion-stats': return json(res, 200, {
		rows: [{ table: 'spawn2', counts: { 0: '12', 2: '5' } }, { table: 'zone', counts: { 2: '7' } }],
		names: ['Classic', 'Kunark', 'Velious'],
	});
	case 'GET policy': {
		const set = sets[Number(q.get('changeset'))];
		const ans = { schema: { sections: [{ name: 'qol', keys: [{ name: 'npc_level', kind: 'boolean', server: false }, { name: 'auto_loot', kind: 'boolean', server: false }] }, { name: 'client', keys: [{ name: 'min_build', kind: 'version', server: true }] }], max_client_bytes: 16384, max_value_bytes: 8192 }, current: judged(policy) };
		if (set) {
			const rows = set.rows.filter((r) => r.table === 'hs_client_policy');
			const after = policy.map((e) => ({ ...e })).filter((e) => !rows.some((r) => r.op === 'delete' && r.key.section === e.section && r.key.name === e.name));
			for (const r of rows) if (r.after) { const e = after.find((x) => x.section === r.key.section && x.name === r.key.name); if (e) e.value = r.after.value; else after.push({ section: r.key.section, name: r.key.name, value: r.after.value, kind: '', server: false }); }
			Object.assign(ans, { after: judged(after), changeset: { id: set.id, state: set.state, rows } });
		}
		return json(res, 200, ans);
	}
	case 'GET quest-data': { const qq = (q.get('q') ?? '').toLowerCase(); return json(res, 200, { items: questItems().filter((i) => !qq || i.name.toLowerCase().includes(qq) || i.title.toLowerCase().includes(qq)), next: null }); }
	case 'GET quest-data/schema': return json(res, 200, QUEST_SCHEMA);
	case 'POST quest-data/check': {
		if (!body.document) return err(res, 400, 'bad_request', 'document is missing');
		let d; try { d = JSON.parse(body.document); } catch (e) { return json(res, 200, { name: null, ok: false, canonical: null, base_hash: null, errors: ['structure: ' + e.message], warnings: [], has_say: false, has_trade: false, hooks: [], compiled_bytes: 0, references: false, scripts: [] }); }
		return json(res, 200, { name: d.name, ok: true, canonical: body.document, base_hash: crypto.createHash('sha256').update(body.document).digest('hex'), errors: [], warnings: [], has_say: d.say.length > 0, has_trade: d.trade.length > 0, hooks: [], compiled_bytes: body.document.length, references: true, scripts: ['qeynos/Captain_Tillin.lua'] });
	}
	case 'GET admins': return json(res, 200, { items: admins, next: null });
	case 'POST admins': { const a = { ...admins[1], id: admins.length + 1, name: body.name, role: body.role, must_change_password: true, totp_enrolled: false }; admins.push(a); return json(res, 200, { id: a.id, name: a.name, role: a.role, temporary_password: 'Tmp-walk-123' }); }
	case 'POST changesets/9/reject': return json(res, 200, { ...cs(9, 'rejected'), review_note: body.note });
	case 'POST quests/tests': setTimeout(() => wsClients.forEach((c) => c.event('jobs/5', { state: 'finished', finished: true, offset: 0, output: 'test output line\n', next: 17, truncated: false, result: { ok: true } })), 300); return json(res, 202, { job: 5, state: 'queued' });
	case 'GET jobs/5': return json(res, 200, { id: 5, state: 'finished', output: 'test output line\n', next: 17, finished: true, truncated: false, result: { ok: true } });
	case 'GET audit': return json(res, 200, { items: [{ id: 3, at: '2026-12-13 10:00:00', source: 'control', admin_id: 1, admin_name: 'owner1', role: 'owner', request_id: 'r1', action: 'changeset.publish', result: 'ok', target_type: 'changeset', target_key: '7', changeset_id: 7, content_version: 41, before: '{}', after: '{"state":"published"}', message: null, seal_seq: 3 }], next: null });
	case 'GET audit/verify': return json(res, 200, { ok: true, checked: 3, head_seq: 3, break: null, problem: '', old_unsealed: [] });
	case 'GET tokens': return json(res, 200, { items: [{ id: 1, admin_id: 1, name: 'ci', role: 'owner', created_at: 1765000000, last_used_at: null, expires_at: Math.floor(Date.now()/1000)+86400, revoked_at: null }], next: null });
	case 'POST tokens': return json(res, 201, { id: 2, admin_id: 1, name: body.name, role: 'owner', created_at: 1765600000, last_used_at: null, expires_at: null, revoked_at: null, token: 'hst_secretshownonce', expires_at: Math.floor(Date.now()/1000)+86400 });
	}
	let mm;
	if ((mm = /^changesets\/(\d+)$/.exec(p)) && m === 'GET' && sets[mm[1]]) return json(res, 200, sets[mm[1]]);
	if ((mm = /^changesets\/(\d+)\/rows$/.exec(p)) && m === 'PUT') { const [code, b] = putContent(Number(mm[1]), body); return json(res, code, b); }
	if ((mm = /^changesets\/(\d+)\/rows$/.exec(p)) && m === 'DELETE' && sets[mm[1]]) { const k = q.get('key'); sets[mm[1]].rows = sets[mm[1]].rows.filter((r) => !(r.table === q.get('table') && JSON.stringify(r.key) === k)); return json(res, 200, { changeset: Number(mm[1]), removed: true }); }
	if ((mm = /^changesets\/(\d+)\/validate$/.exec(p)) && sets[mm[1]]) {
		const set = sets[mm[1]];
		const npc = set.rows.find((r) => r.table === 'npc_types');
		if (npc && conflictAtValidate) {
			// someone published a newer npc_types 7 meanwhile: the walk's draft conflicts
			conflictAtValidate = false;
			ROWS.npc_types[7] = { ...ROWS.npc_types[7], name: 'a_guard_v2', runspeed: '1.5' };
			const v = { problems: [], warnings: [], conflicts: [{ table: 'npc_types', key: npc.key, op: npc.op, why: 'changed since it was drafted' }], message: 'rows changed since they were drafted' };
			set.validation = v;
			return err(res, 409, 'conflict', 'rows changed since they were drafted', v);
		}
		set.validation = { problems: [], warnings: [], conflicts: [] };
		return json(res, 200, { ok: true, ...set.validation });
	}
	if ((mm = /^changesets\/(\d+)\/publish$/.exec(p)) && sets[mm[1]]) { const set = sets[mm[1]]; Object.assign(set, { state: 'published', published_by: 'owner1', published_at: 1765600200, content_version: 43, live_state: 'pending' }); for (const r of set.rows) if (r.table === 'npc_types' && r.after) ROWS.npc_types[r.key.id] = { ...ROWS.npc_types[r.key.id], ...r.after }; else if (r.table === 'hs_quest') { if (r.after) ROWS.hs_quest[r.key.name] = { name: r.key.name, document: r.after.document }; else delete ROWS.hs_quest[r.key.name]; } setTimeout(() => wsClients.forEach((c) => c.event('changesets', { action: 'publish', id: set.id, state: 'published' })), 50); return json(res, 200, { id: set.id, state: 'published', live_state: 'pending', version: 43, rows: set.rows.length, warnings: [] }); }
	if ((mm = /^content\/([a-z_0-9]+)$/.exec(p)) && m === 'GET') {
		const t = TABLES.find((x) => x.name === mm[1]);
		const qq = q.get('q') ?? '';
		if (t?.name === 'db_str') {
			const rows = ROWS.db_str.filter(row => (!q.has('type') || row.type === q.get('type')) &&
				(!q.has('id') || row.id === q.get('id')) && (!qq || row.id === qq || row.value.toLowerCase().includes(qq.toLowerCase())));
			const start = Number(q.get('after') || 0);
			const end = start + Number(q.get('limit') || 50);
			const items = rows.slice(start, end).map(({ type,id,value }) => ({ key:{ type,id }, label:value }));
			return json(res, 200, { table:t.name, items, total:rows.length, next:end < rows.length ? String(end) : null });
		}
		const items = Object.values(ROWS[mm[1]] ?? {})
			.filter((r) => ['loottable_id', 'lootdrop_id', 'merchantid', 'event_', 'type', 'emoteid', 'tradeskill', 'recipe_id', 'npc_spells_id', 'aura_type', 'spawn_type', 'movement', 'item_evo_id', 'item_evolve_level'].every((key) => !q.has(key) || q.get(key) === r[key]))
			.filter((r) => !qq || Object.values(r).some((v) => String(v).includes(qq)) ||
				(t.name === 'items_evolving_details' && ROWS.items[r.item_id]?.Name.toLowerCase().includes(qq.toLowerCase())))
			.map((r) => ({ key: Object.fromEntries(t.key.map((k) => [k, r[k]])), label: t.label ? r[t.label] : null,
				...(t.name.startsWith('tradeskill_recipe') || t.name === 'alternate_currency' ? r : {}),
				...(t.name === 'items_evolving_details' ? { ...r, item_name: ROWS.items[r.item_id]?.Name } : {}),
				...(t.name === 'auras' ? { spell_name: ROWS.spells_new[r.spell_id]?.name, npc_name: ROWS.npc_types[r.npc_type]?.name, casting_name: ROWS.spells_new[r.type]?.name, aura_type: r.aura_type, spawn_type: r.spawn_type, movement: r.movement, distance: r.distance, duration: r.duration, spell_id: r.spell_id, npc_type: r.npc_type, cast_time: r.cast_time, icon: r.icon } : {}),
				...(t.name === 'bot_spells_entries' ? { ...r, spell_name: ROWS.spells_new[r.spell_id]?.name,
					spell_mana: r.spell_id === '3' ? '75' : '40', spell_recast: r.spell_id === '3' ? '2500' : '6000' } : {}),
				...(t.name === 'npc_spells_entries' ? { ...r, spell_name: ROWS.spells_new[r.spellid]?.name } : {}),
				...(t.name === 'npc_emotes' ? { emoteid: r.emoteid, event_: r.event_, type: r.type } : {}) }));
		// Split the full directory across two pages while preserving single-chain previews.
		if (t.name === 'items_evolving_details' && q.get('limit') === '500' && !q.has('item_evo_id')) {
			const start = Number(q.get('after') || 0);
			return json(res, 200, { table: t.name, items: items.slice(start, start + 2), next: start + 2 < items.length ? String(start + 2) : null });
		}
		// Small pages expose cursor reuse when an emote filter changes.
		if (t.name === 'npc_emotes' || (t.name === 'npc_types' && q.has('emoteid'))) {
			const start = Number(q.get('after') || 0);
			const end = start + Number(q.get('limit') || (t.name === 'npc_emotes' ? 1 : 50));
			return json(res, 200, { table: mm[1], items: items.slice(start, end), next: end < items.length ? String(end) : null });
		}
		return json(res, 200, { table: mm[1], items, next: null });
	}
	if ((mm = /^content\/([a-z_0-9]+)\/row$/.exec(p)) && m === 'GET') {
		const key = JSON.parse(q.get('key') ?? '{}'), row = findContentRow(mm[1], key);
		if (!row) return err(res, 404, 'not_found', `no ${mm[1]} ${q.get('key')}`);
		return json(res, 200, { table: mm[1], key, row, base_hash: hashOf(row), editable: mm[1] !== 'merchantlist' || !legacySlot(row) });
	}
	if ((mm = /^content\/([a-z_0-9]+)\/refs$/.exec(p)) && m === 'GET') {
		const key = JSON.parse(q.get('key') ?? '{}');
		const items = mm[1] === 'npc_types' ? npcGroups(key.id).map(spawngroupID => ({ key: { spawngroupID, npcID: key.id }, label: null })) : [];
		const refs = items.length ? [{ table: 'spawnentry', column: 'npcID', value: key.id, count: items.length, at_least: false, items }] : [];
		return json(res, 200, { table: mm[1], key, refs });
	}
	if ((mm = /^admins\/(\d+)$/.exec(p)) && m === 'PATCH') { const a = admins.find((x) => x.id === Number(mm[1])); Object.assign(a, body); return json(res, 200, a); }
	if ((mm = /^admins\/(\d+)\/reset$/.exec(p)) && m === 'POST') return json(res, 200, { id: Number(mm[1]), temporary_password: 'Tmp-reset-456' });
	err(res, 404, 'not_found', `no mock for ${m} ${p}`);
}
const MIME = { '.html': 'text/html', '.js': 'text/javascript', '.css': 'text/css', '.json': 'application/json' };
const srv = http.createServer((req, res) => {
	const u = new URL(req.url, 'http://x');
	if (u.pathname.startsWith('/api/v1/')) {
		let b = ''; req.on('data', (d) => (b += d)); req.on('end', () => {
			log.push(`${req.method} ${u.pathname}${u.search} cookie=${req.headers.cookie ?? ''}`);
			let body = {}; try { body = b ? JSON.parse(b) : {}; } catch {}
			route(req.method, u.pathname.slice(8), u.searchParams, body, req.headers.authorization, res);
		});
		return;
	}
	if (u.pathname === '/__log') return json(res, 200, log);
	const f = path.join(ROOT, u.pathname === '/' ? 'index.html' : path.normalize(u.pathname));
	if (!f.startsWith(ROOT) || !fs.existsSync(f) || fs.statSync(f).isDirectory()) { res.writeHead(404, HDR); return res.end(); }
	res.writeHead(200, { ...HDR, 'Content-Type': MIME[path.extname(f)] ?? 'application/octet-stream' });
	res.end(fs.readFileSync(f));
});
srv.on('upgrade', (req, sock) => {
	const u = new URL(req.url, 'http://x');
	log.push(`UPGRADE ${u.pathname} ticket=${u.searchParams.get('ticket') ? 'yes' : 'no'}`);
	const acc = crypto.createHash('sha1').update(req.headers['sec-websocket-key'] + '258EAFA5-E914-47DA-95CA-C5AB0DC85B11').digest('base64');
	sock.write(`HTTP/1.1 101 Switching Protocols\r\nUpgrade: websocket\r\nConnection: Upgrade\r\nSec-WebSocket-Accept: ${acc}\r\n\r\n`);
	const frame = (op, payload) => { const p = Buffer.from(payload); const h = p.length < 126 ? Buffer.from([0x80 | op, p.length]) : Buffer.from([0x80 | op, 126, p.length >> 8, p.length & 255]); sock.write(Buffer.concat([h, p])); };
	const c = { event: (topic, data) => frame(1, JSON.stringify({ type: 'event', topic, data })), close: (code) => { const b = Buffer.alloc(2); b.writeUInt16BE(code); frame(8, b); sock.end(); } };
	wsClients.push(c);
	let buf = Buffer.alloc(0);
	sock.on('data', (d) => {
		buf = Buffer.concat([buf, d]);
		while (buf.length >= 6) {
			const op = buf[0] & 15; let len = buf[1] & 127, off = 2;
			if (len === 126) { len = buf.readUInt16BE(2); off = 4; }
			if (buf.length < off + 4 + len) return;
			const mask = buf.subarray(off, off + 4); const pl = Buffer.from(buf.subarray(off + 4, off + 4 + len)).map((x, i) => x ^ mask[i % 4]);
			buf = buf.subarray(off + 4 + len);
			if (op === 8) { sock.end(); return; }
			if (op === 1) { const m = JSON.parse(pl.toString()); log.push(`WS ${pl.toString()}`); if (m.type === 'subscribe') frame(1, JSON.stringify({ type: 'subscribed', topics: m.topics })); }
		}
	});
	sock.on('close', () => { wsClients = wsClients.filter((x) => x !== c); log.push('WS closed'); });
	sock.on('error', () => {});
	setTimeout(() => c.event('world', { connected: true, zones: 1, event: 'zones.changed' }), 500);
});
srv.listen(PORT, '127.0.0.1', () => console.log('mock on', srv.address().port));
