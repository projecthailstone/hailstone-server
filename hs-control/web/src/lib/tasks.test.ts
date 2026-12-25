import { expect, it, vi } from 'vitest';
import { parseHash } from './router';
import {
	blankActivity, changeActivity, checkTask, cloneTask, experienceHint, journalState, pickedValue, stageTask,
	taskModel, taskPlan, taskQuery, timerHint, validateSequence, type TaskData,
} from './tasks';

function original(): TaskData {
	const model = taskModel('11');
	Object.assign(model.row, { title: 'Delivery', enabled: '1', type: '1', lock_activity_id: '0' });
	model.activities = [0,1,2].map(i => ({ ...blankActivity('11', i), target_name: 'NPC ' + i, step: String(i) }));
	model.activities[2].req_activity_id = '0';
	return { ...model, sets: [], classRestrictions: false };
}

it('accepts short searches and validates task and objective identities', () => {
	expect(parseHash('#/tasks?id=11')).toMatchObject({ name: 'tasks', query: { id: '11' } });
	expect(taskQuery(' Delivery ', 25)).toEqual({ q: 'Delivery', offset: '25' });
	expect(() => taskQuery('é'.repeat(41), 0)).toThrow(/80/);
	expect(() => taskQuery('a', -1)).toThrow();
	const source = original();
	expect(checkTask(source, '11')).toBe(source);
	expect(() => checkTask(source, '12')).toThrow(/selection changed/);
	source.activities[0].activityid = '1';
	expect(() => checkTask(source, '11')).toThrow(/selection changed/);
	source.activities[0].taskid = '12';
	expect(() => checkTask(source, '11')).toThrow(/selection changed/);
});

it('keeps the runtime list delimiters and timer group semantics', () => {
	expect(pickedValue('zones', '801', '10')).toBe('801;10');
	expect(pickedValue('npc_match_list', 'Guard', '101')).toBe('Guard|101');
	expect(pickedValue('reward_id_list', '501,4', '502')).toBe('501,4|502');
	expect(() => pickedValue('reward_id_list', '501,4', '501')).toThrow(/Already/);
	expect(pickedValue('item_id_list', null, '42')).toBe('42');
	expect(pickedValue('replay_timer_group', '9', '10')).toBe('10');
	expect(pickedValue('request_timer_group', '11', '12')).toBe('12');
	expect(timerHint('7384')).toBe('2h 3m 4s');
	expect(experienceHint('-6505')).toBe('5% of a level, capped at level 65.');
	expect(experienceHint('-100')).toMatch(/no experience/);
});

it('moves references with activities, retaining step slots and partial changed keys', () => {
	const source = original();
	const form = taskModel('12', source);
	const { model, index } = changeActivity(form, 0, 'Down');
	expect(index).toBe(1);
	expect(model.activities.map(a => a.step)).toEqual(['0','1','2']);
	expect(model.activities[1].target_name).toBe('NPC 0');
	expect(model.row.lock_activity_id).toBe('1');
	expect(model.activities[2].req_activity_id).toBe('1');
	const changes = taskPlan(model, source).changes;
	expect(changes).toHaveLength(4);
	expect(changes[0].put.row).toEqual({ lock_activity_id: '1' });
	expect(changes[3].put).toEqual({ op:'update', table:'task_activities', key:{ taskid:'11', activityid:'2' },
		row:{ req_activity_id:'1' }, partial:true });
	expect(changeActivity(model, 1, 'Up').model).toEqual(form);
	expect(() => changeActivity(form, 0, 'Remove')).toThrow(/Clear the lock/);
	expect(form.activities).toEqual(source.activities);
});

it('repairs gaps explicitly and disallows missing or cyclic dependencies', () => {
	const source = original();
	source.activities.splice(1,1);
	expect(() => taskPlan(source, source)).toThrow(/consecutive/);
	const { model } = changeActivity(source, 1, 'Reindex');
	expect(taskPlan(model, source).changes.map(c => [c.put.op,c.put.key.activityid]))
		.toEqual([['insert','1'],['delete','2']]);
	model.activities[0].req_activity_id = '1';
	expect(() => validateSequence(model)).toThrow(/cycle/);
	model.activities[0].req_activity_id = '12';
	expect(() => validateSequence(model)).toThrow(/Unknown/);
});

it('limits activity counts and validates ranges before draft creation', () => {
	const source = original();
	source.activities = Array.from({ length:20 }, (_, i) => blankActivity('11', i));
	expect(() => changeActivity(source, 0, 'Clone')).toThrow(/20/);
	expect(() => changeActivity(source, 0, 'Add')).toThrow(/20/);
	source.activities[0].goalcount = '-1';
	expect(() => taskPlan(source)).toThrow(/goalcount/);
	source.activities[0].goalcount = '1';
	source.row.min_level = '40';
	source.row.max_level = '10';
	expect(() => taskPlan(source)).toThrow(/below/);
	source.row.max_level = '0';
	source.activities[0].min_x = 'Infinity';
	expect(() => taskPlan(source)).toThrow(/finite/);
});

it('creates disabled clones with new composite keys and excludes set links', () => {
	const source = original();
	source.sets.push({ id:'8', taskid:'11' });
	expect(() => taskPlan(source, source, false, true)).toThrow(/set links/);
	const clone = cloneTask(source, '12');
	clone.row.id = '13';
	const plan = taskPlan(clone, source, true);
	expect(plan.changes.map(c => c.put.table)).toEqual(['tasks', ...Array(3).fill('task_activities')]);
	expect(plan.changes[0].put.row).toMatchObject({ id:'13', enabled:'0', title:'Delivery (Clone)' });
	expect(plan.changes[2].put.row).toMatchObject({ taskid:'13', activityid:'1' });
	source.row.reward_method = '3';
	expect(() => cloneTask(source,'12')).toThrow(/Selectable/);
	expect(() => taskPlan(clone, source, true)).toThrow(/Selectable/);
});

it('deletes activities first and verifies every before image before sending any writes', async () => {
	const source = original();
	const plan = taskPlan(source, source, false, true);
	expect(plan.changes.map(c => c.put.table)).toEqual([...Array(3).fill('task_activities'), 'tasks']);
	const api = {
		call: vi.fn().mockResolvedValueOnce({ ...source, sets:[{id:'2',taskid:'11'}] }).mockResolvedValue(source),
		contentRow: vi.fn().mockResolvedValueOnce({ editable:false })
			.mockImplementation(async (table, key) => ({ editable:true, base_hash:'hash',
				row: table === 'tasks' ? source.row : source.activities[Number(key.activityid)] })),
		createChangeset: vi.fn().mockResolvedValue({ id: 31 }),
		putRow: vi.fn().mockResolvedValueOnce({}).mockRejectedValueOnce(new Error('Lost reply')),
	};
	const progress = vi.fn();
	const run = () => stageTask(api, source, plan, progress, () => false);
	await expect(run()).rejects.toThrow(/changed/);
	await expect(run()).rejects.toThrow(/changed/);
	expect(api.createChangeset).not.toHaveBeenCalled();
	await expect(run()).rejects.toThrow(/Lost reply/);
	expect(api.putRow).toHaveBeenCalledTimes(2);
	expect(api.putRow).toHaveBeenCalledWith(31, { ...plan.changes[0].put, base_hash:'hash' });
	expect(progress).toHaveBeenLastCalledWith(31,1);
});

it('simulates initial sequence, optional and prerequisite gates as the runtime does', () => {
	const a = original().activities;
	a[1].step = a[2].step = '0';
	expect(journalState(a, [])).toEqual({ active:['0'], complete:false });
	expect(journalState(a, ['0']).active).toEqual(['1','2']);
	a[0].optional = '1';
	expect(journalState(a, []).active).toEqual(['0','1']);
	a[2].step = '4';
	a[1].step = '2';
	expect(journalState(a, ['0']).active).toEqual(['1','2']);
	expect(journalState(a, ['0','1','2']).complete).toBe(true);
	a[2].req_activity_id = '-1';
	expect(journalState(a, ['0']).active).toEqual(['1']);
});

it('preserves published zero goal counts during unrelated edits', () => {
	const source = original();
	source.activities[0].goalcount = '0';
	const model = taskModel('12', source);
	model.row.title = 'Revised title';
	const { changes } = taskPlan(model, source);
	expect(changes).toHaveLength(1);
	expect(changes[0].put).toMatchObject({ table: 'tasks', row: { title: 'Revised title' } });
	expect(model.activities[0].goalcount).toBe('0');
});
