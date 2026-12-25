import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import { draftItemNames, evolutionGroups, matchingChains, loadEvolutionRows, stageSeed, stageSubtype, chainStages, evolutionTable, stageGoal, stageProblems } from './evolving';
import type { ChangeSetRow } from './api-types';

const stage = { id: '8', item_id: '11', item_evo_id: '92', item_evolve_level: '1',
	type: '1', sub_type: '0', required_amount: '9223372036854775807' };

it('preserves full stage amounts and bounds the signed level', () => {
	expect(stageProblems(stage)).toEqual({});
	expect(stageGoal(stage)).toContain(stage.required_amount);
	expect(stageProblems({ ...stage, item_evolve_level: '128', required_amount: '9223372036854775808' }))
		.toMatchObject({ item_evolve_level: expect.any(String), required_amount: expect.any(String) });
	expect(stageGoal({ ...stage, required_amount: '0' })).toContain('disabled');
});

it('uses runtime subtype syntax and limits', () => {
	const problem = (type: string, sub_type: string) => stageProblems({ ...stage, type, sub_type }).sub_type;
	expect(problem('1', '3')).toBeUndefined();
	expect(problem('1', '1.2')).toBeTruthy();
	expect(problem('2', '255')).toBeUndefined();
	expect(problem('2', '256')).toBeTruthy();
	expect(problem('99', '0')).toBeUndefined();
	for (const type of ['3', '4']) {
		expect(problem(type, '1.65535')).toBeUndefined();
		for (const value of ['01', '0', '1.1', '1,2', '3.', '65536', '1..2']) expect(problem(type, value)).toBeTruthy();
	}
});

it('orders stages by level after merging drafts, excluding moved and deleted stages', () => {
	const published = ['8', '9', '10'].map(id => ({ ...stage, key: { id }, label: stage.item_id, item_name: 'Ring' }));
	const base: ChangeSetRow = { table: evolutionTable, op: 'update', seq: 1, key: { id: '8' }, base_hash: 'a', before: stage, after: stage };
	const rows = chainStages('92', published, [
		{ ...base, after: { ...stage, item_evolve_level: '2' } },
		{ ...base, key: { id: '9' }, after: { ...stage, item_evo_id: '91' } },
		{ ...base, key: { id: '10' }, op: 'delete', after: null },
		{ ...base, key: { id: '12' }, op: 'insert', after: { ...stage, id: '12', item_id: '14' } },
	]);
	expect(rows.map(row => row.key.id)).toEqual(['12', '8']);
	expect(rows[1].item_name).toBe('Ring');
	expect(rows[0].item_name).toBeUndefined();
});

it('searches whole chains across mixed types and orders levels numerically', () => {
	expect(parseHash('#/evolving-items?evoId=92')).toMatchObject({name:'evolving-items',query:{evoId:'92'}});
	const first = { ...stage,key:{id:'8'},label:'11',item_name:'Ash Ring' };
	const second = { ...first,key:{id:'7'},label:'12',item_name:'Ember Ring',type:'4',item_evolve_level:'2' };
	const other = { ...first,key:{id:'9'},label:'13',item_name:'Mantle',item_evo_id:'91' };
	const { groups,nextId,nextChain } = evolutionGroups([second,first,other],[]);
	expect(groups.map(g => g.id)).toEqual(['91','92']);
	expect(groups[1].summary).toBe('Ash Ring, Ember Ring');
	expect(matchingChains(groups,'ASH','4').map(g => g.id)).toEqual(['92']);
	expect(matchingChains(groups,'12','1').map(g => g.id)).toEqual(['92']);
	expect(matchingChains(groups,'92','3')).toEqual([]);
	expect(nextId).toBe('10');
	expect(nextChain).toBe('93');
});

it('keeps draft changes, previous objectives and 64-bit quantities intact', () => {
	const first = { ...stage,key:{id:'8'},label:'11',item_name:'Ash Ring' };
	const change:ChangeSetRow = { table:evolutionTable,op:'update',seq:1,key:{id:'8'},base_hash:'base',before:stage,
		after:{ ...stage, item_evo_id:'91',type:'3',sub_type:'1.2' } };
	const rename:ChangeSetRow = { ...change,table:'items',key:{id:'11'},after:{Name:'Revised'} };
	const { groups,nextId,nextChain } = evolutionGroups([first],[change,rename]);
	expect(groups.map(g => g.id)).toEqual(['91']);
	expect(groups[0].summary).toBe('Revised');
	expect(nextChain).toBe('93');
	const last = groups[0].stages[0];
	expect(stageSeed(nextId,'91',last)).toMatchObject({stage:'9',item_evolve_level:'2',type:'3',sub_type:'1.2',required_amount:stage.required_amount});
	expect(stageSeed(nextId,nextChain)).toMatchObject({stage:'9',item_evo_id:'93',item_evolve_level:'1',type:'1',sub_type:'0',required_amount:'1'});
	expect(stageSubtype(last,new Map([['1','Human']]))).toBe('Human (#1), #2');
	expect(stageSubtype({ type:'4',sub_type:'1.2' })).toBe('#1, #2');
	expect(evolutionGroups([{ ...first,key:{id:'4294967295'},item_evo_id:'4294967295' }],[])).toMatchObject({nextId:'',nextChain:''});
});

it('resolves only distinct draft item links with matching response keys', async () => {
	const entry:ChangeSetRow = { table:evolutionTable,op:'insert',seq:1,key:{id:'8'},base_hash:null,before:null,after:stage };
	const api = { contentRow:vi.fn().mockResolvedValue({key:{id:'11'},row:{Name:'Ash'}}) };
	const other = { ...entry,after:{ ...stage,item_id:'12' } };
	const names = await draftItemNames(api,[],[entry,entry,other],() => false);
	expect([...names]).toEqual([['11','Ash']]);
	expect(api.contentRow).toHaveBeenCalledTimes(2);
	expect(evolutionGroups([],[entry],names).groups[0].summary).toBe('Ash');
});

it('rejects duplicate pages rather than using a partial chain for ID suggestions', async () => {
	const row = { ...stage,key:{id:'8'} };
	const api = { contentSearch:vi.fn().mockResolvedValueOnce({items:[row],next:'cursor'})
		.mockResolvedValueOnce({items:[row],next:null}) };
	await expect(loadEvolutionRows(api,() => false)).rejects.toThrow(/Refresh/);
	expect(api.contentSearch).toHaveBeenLastCalledWith(evolutionTable,{limit:500,after:'cursor'});
	expect(await loadEvolutionRows(api,() => true)).toEqual([]);
	expect(api.contentSearch).toHaveBeenCalledTimes(2);
});
