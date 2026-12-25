import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import { botCast, botDirectory, botSpellPage, loadBotEntries, nextBotEntry, suggestBotSpellType, botLists, botSpellProblems, botTypes, previewBotSpells } from './botSpells';

const row = { id: '10', npc_spells_id: '3002', spell_id: '3', type: '0', minlevel: '1', maxlevel: '255',
	min_hp: '25', max_hp: '0', resist_adjust: '-32768', bucket_comparison: '0' };

it('maps class lists and uses Hailstone bot spell types', () => {
	expect(Object.keys(botLists)).toHaveLength(16);
	expect(botLists['3002']).toBe('Cleric');
	expect(Object.keys(botTypes)).toHaveLength(76);
	for (const type of ['0', '57', '100', '101', '113', '200', '201', '202', '203']) expect(botSpellProblems({ ...row, type })).toEqual({});
	for (const type of ['58', '99', '114', '199', '204']) expect(botSpellProblems({ ...row, type }).type).toBeTruthy();
});

it('accepts custom lists and rejects entries that would truncate or ignore a gate', () => {
	expect(botSpellProblems({ ...row, npc_spells_id: '50', bucket_name: 'gate', bucket_value: '0' })).toEqual({});
	for (const [key, value] of Object.entries({ id: '0', spell_id: '1', npc_spells_id: '0', maxlevel: '0',
		minlevel: '256', min_hp: '101', max_hp: '24', resist_adjust: '32768', bucket_name: 'gate', bucket_comparison: '10' }))
		expect(botSpellProblems({ ...row, [key]: value })[key]).toBeTruthy();
});

it('overrides parent spells regardless of level and re-evaluates inheritance after draft deletes and moves', () => {
	const child = { key: { id: '1' }, npc_spells_id: '3002', label: '3', minlevel: '50' };
	const inherited = { key: { id: '2' }, npc_spells_id: '50', label: '3', minlevel: '1' };
	const published = [child, inherited];
	expect(previewBotSpells('3002', '50', published, []).map((r) => r.key.id)).toEqual(['1']);
	const change = { table: 'bot_spells_entries', key: child.key, seq: 1, base_hash: null, before: null };
	const deleted = previewBotSpells('3002', '50', published, [{ ...change, op: 'delete', after: null }]);
	expect(deleted).toMatchObject([{ inherited: true, key: { id: '2' } }]);
	const moved = previewBotSpells('3002', '50', published, [
		{ ...change, op: 'update', after: { npc_spells_id: '3004', spell_id: '3' } },
		{ ...change, key: { id: '4' }, op: 'insert', after: { npc_spells_id: '3002', spell_id: '5' } },
	]);
	expect(moved.map((r) => r.key.id)).toEqual(['4', '2']);
	expect(moved[0].draft).toBe(true);
	expect(child.npc_spells_id).toBe('3002');
});

it('filters the bot class directory by exact ID, class or custom header name', () => {
	const directory = {
		items:[{id:'3002',name:'Light',parent_list:'50',spell_count:'1'},
			{id:'3010',name:'Shaman',parent_list:'0',spell_count:'3'},
			{id:'50',name:'Parent',parent_list:'0',spell_count:'2'}], nextId:'12',
	};
	expect(parseHash('#/bot-spell-lists?id=3002')).toMatchObject({ name:'bot-spell-lists',query:{id:'3002'} });
	expect(botDirectory(directory,'')).toHaveLength(2);
	expect(botDirectory(directory,'cleric')).toEqual([directory.items[0]]);
	expect(botDirectory(directory,'IGH')).toEqual([directory.items[0]]);
	expect(botDirectory(directory,'3010')).toEqual([directory.items[1]]);
	expect(botDirectory(directory,'300')).toHaveLength(0);
});

it('skips draft IDs without reserving a key or wrapping an exhausted uint32', () => {
	const change = { table:'bot_spells_entries',key:{id:'12'},seq:1,op:'insert' as const,base_hash:null,before:null,after:row };
	expect(nextBotEntry('12',[change,{ ...change,key:{id:'13'} }])).toBe('14');
	expect(nextBotEntry('12',[{ ...change,table:'npc_spells_entries' }])).toBe('12');
	expect(nextBotEntry('4294967295',[{ ...change,key:{id:'4294967295'} }])).toBe('');
	expect(nextBotEntry('',[])).toBe('');
});

it('uses bot type numbers including nuke zero and resolves actual Hailstone effects', () => {
	expect(suggestBotSpellType({effectid1:'99'})).toBe('2');
	expect(suggestBotSpellType({effectid1:'128'})).toBe('');
	expect(suggestBotSpellType({effectid1:'3',effect_base_value1:'-20'})).toBe('7');
	expect(suggestBotSpellType({effectid12:'33'})).toBe('5');
	expect(suggestBotSpellType({effectid1:'0',goodEffect:'0',effect_base_value1:'-20'})).toBe('0');
	expect(suggestBotSpellType({effectid1:'0',goodEffect:'0',effect_base_value1:'-20',buffduration:'2'})).toBe('8');
	expect(suggestBotSpellType({effectid1:'0',goodEffect:'1',effect_base_value1:'20'})).toBe('1');
});

it('uses spell defaults, free bot casts and the seconds cutoff from botspellsai.cpp', () => {
	const key = {id:'1'};
	expect(botCast({key,manacost:'-1',spell_mana:'30',recast_delay:'-2',spell_recast:'2200',resist_adjust:'0'}))
		.toEqual({mana:'30 (spell)',recast:'2.2 s (spell)',resist:'Spell'});
	expect(botCast({key,manacost:'-2',recast_delay:'9999',resist_adjust:'-5'}))
		.toEqual({mana:'Free',recast:'9999 s',resist:'-5'});
	expect(botCast({key,recast_delay:'10000'}).recast).toBe('Ignored by zone');
	expect(botCast({key,recast_delay:'-1'}).recast).toBe('Spell');
});

it('retains overridden rows for inspection and sorts the complete set before filtering', () => {
	const direct = {key:{id:'1'},npc_spells_id:'3002',label:'3',spell_name:'Blue',minlevel:'7',priority:'10'};
	const inherited = {key:{id:'2'},npc_spells_id:'50',label:'4',spell_name:'Amber',minlevel:'7',priority:'5'};
	const parent = {...direct,key:{id:'3'},npc_spells_id:'50',minlevel:'1',priority:'1'};
	const rows = previewBotSpells('3002','50',[direct,inherited,parent],[],true);
	expect(rows[2]).toMatchObject({inherited:true,overridden:true});
	expect(botSpellPage(rows,'','minlevel',false).map(r => r.key.id)).toEqual(['3','2','1']);
	expect(botSpellPage(rows,'','priority',true).map(r => r.key.id)).toEqual(['1','2','3']);
	expect(botSpellPage(rows,'BLU','spell_name',true)).toHaveLength(2);
	expect(botSpellPage(rows,'4','priority',false).map(r => r.key.id)).toEqual(['2']);
});

it('reads all pages and rejects mixed, duplicate and stale list responses', async () => {
	const entry = {key:{id:'1'},npc_spells_id:'3002',label:'3'};
	const api = { contentSearch:vi.fn().mockResolvedValueOnce({items:[entry],next:'cursor'})
		.mockResolvedValueOnce({items:[{...entry,key:{id:'2'}}],next:null}) };
	const read = () => loadBotEntries(api,'3002',() => false);
	expect(await read()).toHaveLength(2);
	expect(api.contentSearch).toHaveBeenLastCalledWith('bot_spells_entries',{
		limit:500,filters:{npc_spells_id:'3002'},after:'cursor',
	});
	api.contentSearch.mockResolvedValueOnce({items:[entry,entry]});
	await expect(read()).rejects.toThrow(/changed/);
	api.contentSearch.mockResolvedValueOnce({items:[{...entry,npc_spells_id:'3003'}]});
	await expect(read()).rejects.toThrow(/changed/);
	expect(await loadBotEntries(api,'3002',() => true)).toEqual([]);
	expect(api.contentSearch).toHaveBeenCalledTimes(4);
});
