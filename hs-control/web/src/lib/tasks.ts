import type { Api } from './api';
import type { PutRow, RowValues } from './api-types';
import { utf8Bytes } from './columns';
import { paceBatch } from './drafts';

export const taskTables = ['tasks', 'task_activities', 'tasksets'];
export const taskLimit = 25;
export const activityLimit = 20;
export const taskTypes: Record<string, string> = { 0: 'Task', 1: 'Shared task', 2: 'Quest' };
export const activityTypes: Record<string, string> = {
	0: 'None', 1: 'Deliver', 2: 'Kill', 3: 'Loot', 4: 'Speak with', 5: 'Explore',
	6: 'Tradeskill', 7: 'Fish', 8: 'Forage', 9: 'Cast on', 10: 'Use skill on', 11: 'Touch',
	13: 'Collect', 100: 'Give cash',
};
export type TaskPage = { total: number; nextId: string;
	items: { id: string; title: string; type: string; enabled: string; activities: string }[] };
export type TaskData = { row: RowValues; activities: RowValues[]; sets: RowValues[]; classRestrictions: boolean };
export type TaskModel = Pick<TaskData, 'row' | 'activities'>;
export const pickers = {
	reward_id_list: ['item', 'reward items'], item_id_list: ['item', 'activity items'], npc_match_list: ['npc', 'NPCs'],
	zones: ['zone', 'zones'], request_timer_group: ['request', 'request groups'], replay_timer_group: ['replay', 'replay groups'],
} as const;
export type Picker = keyof typeof pickers;
export type TaskChoices = { total: number; items: { id: string; name: string; uses: string; icon: string | null }[] };

export function taskQuery(input: string, offset: number) {
	const q = input.trim();
	if (utf8Bytes(q) > 80 || /[\x00-\x1f\x7f]/.test(q)) throw new Error('Use a title or ID up to 80 UTF-8 bytes.');
	if (!Number.isInteger(offset) || offset < 0 || offset > 4294967295) throw new Error('Invalid offset.');
	return { q, offset: String(offset) };
}

export function pickedValue(field: Picker, old: string | null, id: string) {
	if (!/^[1-9]\d*$/.test(id)) throw new Error('Invalid selection.');
	if (field === 'request_timer_group' || field === 'replay_timer_group') return id;
	const separator = field === 'zones' ? ';' : '|';
	const entries = !old || old === '0' ? [] : old.split(separator);
	if (entries.some(v => (field === 'reward_id_list' ? v.split(',')[0] : v) === id))
		throw new Error('Already selected.');
	return [...entries, id].join(separator);
}

export function checkTask(data: TaskData, id: string) {
	const seen = new Set<string>();
	if (data.row.id !== id || !/^[1-9]\d*$/.test(id) || data.sets.some(row => row.taskid !== id))
		throw new Error('Task selection changed. Reload the record.');
	for (const a of data.activities) {
		if (a.taskid !== id || !a.activityid || !/^(0|[1-9]\d*)$/.test(a.activityid) || seen.has(a.activityid))
			throw new Error('Task activity selection changed. Reload the record.');
		seen.add(a.activityid);
	}
	return data;
}

export function blankActivity(taskid: string, index: number): RowValues {
	return {
		taskid, activityid: String(index), req_activity_id: '-1', step: '0', activitytype: '4', target_name: '',
		goalmethod: '2', goalcount: '1', description_override: '', npc_match_list: '', item_id_list: '', item_list: '',
		dz_switch_id: '0', min_x: '0', min_y: '0', min_z: '0', max_x: '0', max_y: '0', max_z: '0',
		skill_list: '-1', spell_list: '0', zones: '', zone_version: '-1', optional: '0', list_group: '0',
	};
}

export function taskModel(next: string, source?: TaskData): TaskModel {
	if (source) return { row: { ...source.row }, activities: source.activities.map(row => ({ ...row })) };
	return {
		row: {
			id: next, type: '2', duration: '0', duration_code: '0', title: '', description: '', reward_text: '',
			reward_id_list: '', cash_reward: '0', exp_reward: '0', reward_method: '0', reward_points: '0',
			reward_point_type: '0', min_level: '0', max_level: '0', level_spread: '0', min_players: '0', max_players: '0',
			repeatable: '1', faction_reward: '0', completion_emote: '', replay_timer_group: '0', replay_timer_seconds: '0',
			request_timer_group: '0', request_timer_seconds: '0', dz_template_id: '0', lock_activity_id: '-1',
			faction_amount: '0', enabled: '0',
		},
		activities: [blankActivity(next, 0)],
	};
}

export function cloneTask(model: TaskModel, next: string): TaskModel {
	if (model.row.reward_method === '3') throw new Error('Selectable reward sets cannot be cloned here.');
	return {
		row: { ...model.row, id: next, title: (model.row.title ?? '') + ' (Clone)', enabled: '0' },
		activities: model.activities.map(a => ({ ...a, taskid: next })),
	};
}

export type ActivityAction = 'Add' | 'Clone' | 'Remove' | 'Up' | 'Down' | 'Reindex';

// Build a fresh permutation before replacing the model. The lock and
// prerequisites follow their objectives, while step values stay with slots.
export function changeActivity(model: TaskModel, index: number, action: ActivityAction) {
	const row = { ...model.row };
	const activities = model.activities.map(a => ({ ...a }));
	if (action !== 'Reindex' && activities.some((a, i) => a.activityid !== String(i)))
		throw new Error('Activity IDs must start at 0 and be consecutive. Reindex first.');
	if (action === 'Add' || action === 'Clone') {
		if (activities.length >= activityLimit) throw new Error('A task can have at most 20 activities.');
		const slot = activities.length;
		if (action === 'Clone' && !activities[index]) throw new Error('Select an activity to clone.');
		activities.push(action === 'Clone' ? { ...activities[index], activityid: String(slot) } : blankActivity(row.id ?? '', slot));
		index = slot;
	} else if (action === 'Remove') {
		if (!activities[index]) throw new Error('Select an activity to remove.');
		activities.splice(index, 1);
		index = Math.max(0, Math.min(index, activities.length - 1));
	} else if (action !== 'Reindex') {
		const other = index + (action === 'Up' ? -1 : 1);
		if (!activities[index] || !activities[other]) throw new Error('Select adjacent activities.');
		const a = activities[index], b = activities[other];
		activities[index] = { ...b, step: a.step };
		activities[other] = { ...a, step: b.step };
		index = other;
	}
	const ids = new Map(activities.map((a, i) => [a.activityid, String(i)]));
	function remap(old: string | null) {
		if (old == null || old === '-1') return old;
		const next = ids.get(old);
		if (next === undefined) throw new Error('Clear the lock or prerequisite before removing this activity.');
		return next;
	}
	if ('lock_activity_id' in row) row.lock_activity_id = remap(row.lock_activity_id);
	activities.forEach((a, i) => {
		if ('req_activity_id' in a) a.req_activity_id = remap(a.req_activity_id);
		a.activityid = String(i);
	});
	return { model: { row, activities }, index };
}

export function activityLabel(a: RowValues) {
	const target = a.description_override || [a.target_name, a.item_list].filter(Boolean).join(' · ');
	return '#' + a.activityid + ' ' + (activityTypes[a.activitytype ?? ''] ?? 'Type ' + a.activitytype) +
		(target ? ' · ' + target : '') + ' × ' + a.goalcount + (a.optional === '1' ? ' (optional)' : '');
}

export function experienceHint(exp: string | null) {
	const magnitude = -Number(exp);
	if (!Number.isInteger(magnitude) || magnitude <= 0) return '';
	if (magnitude <= 100 || magnitude >= 25700) return 'This value awards no experience.';
	return (magnitude % 100) + '% of a level, capped at level ' + (Math.floor(magnitude / 100) % 256) + '.';
}

export function timerHint(seconds: string | null) {
	const n = Number(seconds);
	if (!Number.isInteger(n) || n <= 0 || n > 4294967295) return '';
	return Math.floor(n / 3600) + 'h ' + Math.floor(n / 60) % 60 + 'm ' + n % 60 + 's';
}

function validateFields({ row, activities }: TaskModel) {
	function range(record: RowValues, key: string, min: number, max: number) {
		const value = record[key];
		if (value == null) return;
		if (!/^-?\d+$/.test(value) || Number(value) < min || Number(value) > max)
			throw new Error(key + ' requires an integer from ' + min + ' to ' + max + '.');
	}
	range(row, 'type', 0, 2);
	range(row, 'enabled', 0, 1);
	for (const field of ['level', 'players']) {
		range(row, 'min_' + field, 0, 255);
		range(row, 'max_' + field, 0, 255);
		const max = Number(row['max_' + field]);
		if (max && Number(row['min_' + field]) > max) throw new Error('Maximum ' + field + ' is below minimum.');
	}
	for (const field of ['duration', 'cash_reward', 'level_spread', 'replay_timer_group', 'replay_timer_seconds',
		'request_timer_group', 'request_timer_seconds', 'dz_template_id']) range(row, field, 0, 4294967295);
	for (const field of ['exp_reward', 'reward_points', 'reward_point_type', 'faction_reward', 'faction_amount'])
		range(row, field, -2147483648, 2147483647);
	for (const a of activities) {
		range(a, 'step', 0, 2147483647);
		range(a, 'goalcount', 0, 2147483647);
		range(a, 'optional', 0, 1);
		range(a, 'zone_version', -1, 32767);
		range(a, 'dz_switch_id', -2147483648, 2147483647);
		range(a, 'list_group', 0, 19);
		for (const key of ['min_x','min_y','min_z','max_x','max_y','max_z']) {
			const value = a[key];
			if (value != null && (!value.trim() || !Number.isFinite(Math.fround(Number(value)))))
				throw new Error(key + ' requires a finite number.');
		}
	}
}

export function validateSequence(model: TaskModel) {
	const { activities, row } = model;
	if (activities.length > activityLimit) throw new Error('A task can have at most 20 activities.');
	if (activities.some((a, i) => a.activityid !== String(i))) throw new Error('Activity IDs must start at 0 and be consecutive.');
	function reference(id: string | null) {
		if (id == null || id === '-1') return -1;
		if (!/^(0|[1-9]\d*)$/.test(id) || Number(id) >= activities.length)
			throw new Error('Unknown lock or prerequisite activity.');
		return Number(id);
	}
	reference(row.lock_activity_id);
	for (let i = 0; i < activities.length; ++i) {
		const seen = new Set<number>();
		let next = i;
		while (next !== -1) {
			if (seen.has(next)) throw new Error('Activity prerequisites contain a cycle.');
			seen.add(next);
			next = reference(activities[next].req_activity_id);
		}
	}
}

type Change = { before?: RowValues; put: PutRow };
export type TaskPlan = { title: string; changes: Change[] };
export function taskPlan(model: TaskModel, source?: TaskData, clone = false, remove = false): TaskPlan {
	const old = clone ? undefined : source;
	const id = model.row.id;
	if (!id || !/^[1-9]\d*$/.test(id) || Number(id) > 2147483647) throw new Error('Use a positive task ID up to 2147483647.');
	if (source) checkTask(source, source.row.id!);
	if (source && source.activities.length > activityLimit) throw new Error('This task exceeds the supported activity count.');
	if (old && id !== old.row.id) throw new Error('Task ID cannot change.');
	if (clone && (!source || source.row.id === id)) throw new Error('Choose a new ID for the clone.');
	if (source?.row.reward_method === '3' || model.row.reward_method === '3')
		throw new Error('Selectable task rewards require their associated reward sets.');
	if (remove && (!old || old.sets.length)) throw new Error('Remove task set links before deleting.');
	const changes: Change[] = [];
	function change(table: string, key: RowValues, before?: RowValues, after?: RowValues) {
		if (!after) {
			if (before) changes.push({ before, put: { table, key, op: 'delete' } });
		} else if (!before) {
			changes.push({ put: { table, key, op: 'insert', row: { ...after, ...key }, partial: true } });
		} else {
			const row = Object.fromEntries(Object.entries(after).filter(([k,v]) => !(k in key) && v !== before[k]));
			if (Object.keys(row).length) changes.push({ before, put: { table, key, op: 'update', row, partial: true } });
		}
	}
	const prior = new Map(old?.activities.map(a => [a.activityid!, a]));
	if (!remove) {
		if (!model.row.title?.trim()) throw new Error('Enter a task title.');
		validateSequence(model);
		validateFields(model);
		change('tasks', { id }, old?.row, model.row);
		for (const a of model.activities) {
			const activityid = a.activityid!;
			change('task_activities', { taskid: id, activityid }, prior.get(activityid), a);
			prior.delete(activityid);
		}
	}
	for (const [activityid, before] of prior) change('task_activities', { taskid: id, activityid }, before);
	if (remove) change('tasks', { id }, old?.row);
	if (!changes.length) throw new Error('No changes to stage.');
	return { title: (remove ? 'Delete' : clone ? 'Clone' : old ? 'Edit' : 'Create') + ' task #' + id, changes };
}

export async function stageTask(api: Pick<Api, 'call' | 'contentRow' | 'createChangeset' | 'putRow'>, source: TaskData | undefined,
	plan: TaskPlan, progress: (draft: number, count: number) => void, disposed: () => boolean) {
	const stale = 'Task data changed. Reload before staging.';
	if (source) {
		const fresh = await api.call<TaskData>('GET task', { query: { id: source.row.id! } });
		if (JSON.stringify(fresh) !== JSON.stringify(source)) throw new Error(stale);
	}
	const puts: PutRow[] = [];
	let checked = 0;
	for (const { before, put } of plan.changes) {
		if (!before) { puts.push(put); continue; }
		await paceBatch(checked++);
		if (disposed()) return;
		const stored = await api.contentRow(put.table, put.key);
		if (!stored.editable || !stored.base_hash || Object.keys(before).some(k => before[k] !== stored.row[k])) throw new Error(stale);
		puts.push({ ...put, base_hash: stored.base_hash });
	}
	if (disposed()) return;
	const { id } = await api.createChangeset(plan.title, 'Task editor');
	let count = 0;
	progress(id, 0);
	for (const put of puts) {
		await paceBatch(count);
		if (disposed()) return;
		const result = await api.putRow(id, put);
		progress(id, ++count);
		if (result.problems?.length) throw new Error('Resolve row problems in the draft.');
	}
}

// Same activation order as Tasks::GetActiveElements in common/tasks.h.
// Explicit prerequisites bypass the ordinary sequence and step gates.
export function journalState(activities: RowValues[], completed: string[]) {
	const done = new Set(completed);
	const sequential = activities.every(a => Number(a.step) === 0);
	const required = activities.filter(a => !done.has(a.activityid!) && a.optional !== '1');
	const step = Math.min(...required.map(a => Number(a.step)));
	const active: string[] = [];
	let blocked = false;
	for (const a of activities) {
		if (done.has(a.activityid!)) continue;
		if (Number(a.req_activity_id ?? -1) >= 0) {
			if (!done.has(a.req_activity_id!)) continue;
		} else if (sequential) {
			if (blocked) continue;
			blocked = a.optional !== '1';
		} else if (Number(a.step) > step) continue;
		active.push(a.activityid!);
	}
	return { complete: required.length === 0, active };
}
