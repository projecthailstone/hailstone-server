import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import {
	checkLearningBit, checkRecipe, cloneRecipe, containers, currentEntries, entriesTable, newEntry, recipeFilters,
	recipeModel, recipePlan, recipeQuery, recipeTable, stageRecipe, suggestions, type RecipeData,
} from './tradeskills';

function data():RecipeData {
	const model = recipeModel('8','60');
	Object.assign(model.row,{ name:'Loaf', enabled:'1', must_learn:'34', learned_by_item_id:'503' });
	model.entries.push(newEntry(model,'1','iscontainer','15'));
	model.entries.push({ ...newEntry(model,'1','componentcount','501'), componentcount:'2', salvagecount:'1' });
	model.entries.push(newEntry(model,'1','successcount','502'));
	return { row:model.row, entries:model.entries, items:{}, nextId:'9', nextEntry:'4' };
}

it('keeps recipe URLs, skill filters and safe paging', () => {
	expect(parseHash('#/tradeskills?id=8')).toMatchObject({name:'tradeskills', query:{id:'8'}});
	const filter = recipeFilters({ skill:'60', maxTrivial:'0', q:' Loaf ', sort:'trivial',direction:'desc' });
	expect(recipeQuery(filter,25)).toEqual({ ...filter,q:'Loaf',offset:'25',limit:'25' });
	for (const patch of [{ skill:'-1' },{ maxTrivial:'32768' },{ sort:'constructor' },{ direction:'down' },{ q:'é'.repeat(41) }])
		expect(() => recipeQuery({ ...filter,...patch },0)).toThrow();
	expect(() => recipeQuery(filter,-1)).toThrow();
});

it('uses Hailstone container IDs and keeps ordinary items separate', () => {
	expect(containers[15]).toBe('Oven');
	expect(containers[38]).toBe('Iksar Forge');
	expect(containers[40]).toContain('Qeynos');
	expect(suggestions[60]).toContain(14);
	expect(Object.values(suggestions).flat().every(id => containers[id])).toBe(true);
	const model = recipeModel('9','60',data());
	expect(() => newEntry(model,'4','iscontainer','15')).toThrow(/already selected/);
	expect(newEntry(model,'4','componentcount','15')).toMatchObject({ id:'4',item_id:'15',componentcount:'1',iscontainer:'0' });
	model.removed.push('1');
	expect(newEntry(model,'4','iscontainer','15').iscontainer).toBe('1');
});

it('preserves learning variants and message and visibility bits', () => {
	expect(checkLearningBit('5',2,true)).toBe('6');
	expect(checkLearningBit('54',1,true)).toBe('53');
	expect(checkLearningBit('53',1,false)).toBe('48');
	expect(checkLearningBit('34',16,true)).toBe('50');
	expect(checkLearningBit('34',32,false)).toBe('2');
	const model = recipeModel('9','60',data());
	for (const flag of ['0','1','2','5','6','16','32','34','48']) {
		model.row.must_learn = flag;
		expect(recipePlan(model).changes[0].put.row?.must_learn).toBe(flag);
	}
	for (const flag of ['-1','3','4','64']) {
		model.row.must_learn = flag;
		expect(() => recipePlan(model)).toThrow(/must_learn/);
	}
});

it('clones every entry into a disabled recipe and changes all references when the ID is edited', () => {
	const source = data();
	const model = cloneRecipe(recipeModel('9','60',source),'9','4');
	model.row.id = '11';
	const plan = recipePlan(model,source,true);
	expect(plan.changes.map(c => c.put.key.id)).toEqual(['11','4','5','6']);
	expect(plan.changes.every(c => c.put.op === 'insert')).toBe(true);
	expect(plan.changes[0].put.row).toMatchObject({ name:'Loaf (Clone)', enabled:'0', must_learn:'34', learned_by_item_id:'503' });
	expect(plan.changes[2].put.row).toMatchObject({ recipe_id:'11',componentcount:'2',salvagecount:'1' });
	expect(source.row.enabled).toBe('1');
	expect(() => cloneRecipe(model,'10','2147483646')).toThrow(/No entry/);
	expect(() => newEntry(model,'','successcount','501')).toThrow(/No entry/);
});

it('validates slot totals, optional quest products, separate containers and partial edits', () => {
	const source = data();
	const model = recipeModel('9','60',source);
	model.entries[1].salvagecount = '2';
	expect(recipePlan(model,source).changes.map(c => c.put)).toEqual([
		{ op:'update', table:entriesTable, key:{id:'2'},row:{salvagecount:'2'},partial:true },
	]);
	model.entries[1].componentcount = '10';
	model.entries.push(newEntry(model,'4','componentcount','503'));
	expect(() => recipePlan(model,source)).toThrow(/1 to 10/);
	model.removed.push('3','4');
	expect(() => recipePlan(model,source)).toThrow(/success product/);
	model.row.quest = '1';
	expect(currentEntries(model)).toHaveLength(2);
	expect(recipePlan(model,source).changes.at(-1)?.put).toMatchObject({op:'delete',key:{id:'3'}});
	model.removed.push('1');
	expect(() => recipePlan(model,source)).toThrow(/container/);
	model.row.enabled = '0';
	expect(recipePlan(model,source).changes).toHaveLength(4);
	model.entries[1].iscontainer = '1';
	expect(() => recipePlan(model,source)).toThrow(/separate rows/);
});

it('rejects cross-recipe or duplicate entries and unsupported skill IDs', () => {
	const source = data();
	expect(() => checkRecipe(source,'7')).toThrow(/selection changed/);
	const model = recipeModel('9','60',source);
	model.row.tradeskill = '30000';
	expect(() => recipePlan(model,source)).toThrow(/tradeskill/);
	source.entries[0].recipe_id = '7';
	expect(() => checkRecipe(source,'8')).toThrow(/entry selection changed/);
	source.entries[0].recipe_id = '8';
	source.entries[0].id = '2';
	expect(() => checkRecipe(source,'8')).toThrow(/entry selection changed/);
});

it('rechecks detail and before images, stops on partial failure and never retries', async () => {
	const source = data();
	const plan = recipePlan(recipeModel('9','60',source),source,false,true);
	expect(plan.changes.map(c => c.put.table)).toEqual([entriesTable,entriesTable,entriesTable,recipeTable]);
	const api = {
		call:vi.fn().mockResolvedValueOnce({ ...source,entries:[] }).mockResolvedValue(source),
		contentRow:vi.fn().mockResolvedValueOnce({editable:false}).mockImplementation(async (table,key) =>
			({editable:true,base_hash:'snapshot',row:table === recipeTable ? source.row : source.entries[Number(key.id)-1]})),
		createChangeset:vi.fn().mockResolvedValue({id:31}),
		putRow:vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('Lost reply')),
	};
	const progress = vi.fn();
	const run = () => stageRecipe(api,source,plan,progress,() => false);
	await expect(run()).rejects.toThrow(/changed/);
	await expect(run()).rejects.toThrow(/changed/);
	expect(api.createChangeset).not.toHaveBeenCalled();
	await expect(run()).rejects.toThrow(/Lost reply/);
	expect(api.putRow).toHaveBeenCalledTimes(2);
	expect(api.putRow).toHaveBeenCalledWith(31,{ ...plan.changes[0].put,base_hash:'snapshot' });
	expect(progress).toHaveBeenLastCalledWith(31,1);
});

it('requires repair of legacy success item zero while retaining legitimate zero containers', () => {
	const source = data();
	source.entries[0].item_id = '0';
	source.entries[2].item_id = '0';
	const model = recipeModel('9','60',source);
	model.row.name = 'A revised name';
	expect(() => recipePlan(model,source)).toThrow(/item_id/);
	expect(() => recipePlan(cloneRecipe(model,'9','4'),source,true)).toThrow(/item_id/);
	model.entries[2].item_id = '502';
	expect(recipePlan(model,source).changes.at(-1)?.put.row).toEqual({item_id:'502'});
});
