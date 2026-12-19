import { describe, expect, it } from 'vitest';
import { argState, argsShown, findKind, newStep, readSchema, stepProblems, withForm } from './questkinds';
import { parseQuest } from './questdoc';
import schemaText from './fixtures/quest-schema.json?raw';
import tillin from './fixtures/quests/tillin.json?raw';
import edge from './fixtures/quests/edge.json?raw';

// The fixture is quest-data:schema byte for byte (tests/hs_control_quest_data_test.h SchemaFixtureTest).
const schema = readSchema(JSON.parse(schemaText));

describe('the kind registry from quest-data:schema', () => {
	it('lists every kind in registry order', () => {
		expect(schema.conditions.map((k) => k.name)).toEqual([
			'faction', 'level', 'class', 'race', 'deity', 'gm', 'qglobal', 'bucket', 'task_active', 'task_activity', 'spell_scribed', 'hook',
		]);
		expect(schema.actions).toHaveLength(21);
		expect(schema.actions[0].name).toBe('say');
		expect(schema.templateHelp).toContain('{link:TEXT|LABEL}');
	});

	it('reads forms (the default first), arguments, ranges and references', () => {
		const say = findKind(schema, false, 'say')!;
		expect(say.forms[0]).toBe('quest_say');
		expect(say.forms).toContain('message');
		expect(say.args.map((a) => a.name)).toEqual(['color', 'text']);
		expect(say.args[1].type).toBe('template');
		const faction = findKind(schema, false, 'faction')!;
		expect(faction.args.map((a) => a.name)).toEqual(['faction', 'value', 'temp']);
		expect(faction.args[0]).toMatchObject({ type: 'integer', ref: 'faction', min: 1 });
		expect(faction.args[1]).toMatchObject({ min: -2000, max: 2000 });
		const spawn = findKind(schema, false, 'spawn')!;
		expect(spawn.args.find((a) => a.name === 'x')).toMatchObject({ type: 'number', min: -1000000 });
		expect(findKind(schema, false, 'item_random')!.args[0]).toMatchObject({ type: 'intlist', countMin: 2, countMax: 32, ref: 'item' });
		expect(findKind(schema, false, 'qglobal_set')!.args.find((a) => a.name === 'npc')).toMatchObject({ type: 'target' });
		expect(findKind(schema, true, 'qglobal')!.args.find((a) => a.name === 'value')).toMatchObject({ type: 'scalar', maxLength: 255 });
	});

	it('knows which arguments a form or an op requires or refuses', () => {
		const say = findKind(schema, false, 'say')!;
		const color = say.args[0];
		expect(argState(color, { kind: 'say', form: 'message' })).toBe('required');
		expect(argState(color, { kind: 'say', form: 'say' })).toBe('refused');
		expect(argsShown(say, { kind: 'say', form: 'say' }).map((a) => a.name)).toEqual(['text']);
		const qg = findKind(schema, true, 'qglobal')!;
		const value = qg.args.find((a) => a.name === 'value')!;
		expect(argState(value, { kind: 'qglobal', op: 'set' })).toBe('refused');
		expect(argState(value, { kind: 'qglobal', op: 'eq' })).toBe('required');
	});

	it('makes new steps with their default form and required arguments', () => {
		expect(newStep(findKind(schema, false, 'say')!)).toEqual({ kind: 'say', form: 'quest_say', text: '' });
		expect(newStep(findKind(schema, false, 'ding')!)).toEqual({ kind: 'ding' });
		expect(newStep(findKind(schema, false, 'item')!, 'client')).toEqual({ kind: 'item', form: 'client', item: 1 });
		const s = newStep(findKind(schema, false, 'faction')!);
		expect(s).toEqual({ kind: 'faction', form: 'quest', faction: 1, value: 0, temp: 0 });
	});

	it('drops and adds arguments when the form changes', () => {
		const say = findKind(schema, false, 'say')!;
		const m = withForm(say, { kind: 'say', form: 'say', text: 'x' }, 'message');
		expect(m).toEqual({ kind: 'say', form: 'message', text: 'x', color: 0 });
		expect(withForm(say, m, 'emote')).toEqual({ kind: 'say', form: 'emote', text: 'x' });
	});

	it('checks steps as the compiler does', () => {
		expect(stepProblems(schema, false, { kind: 'say', form: 'say', text: 'hi' })).toEqual([]);
		expect(stepProblems(schema, false, { kind: 'say', form: 'shout' })).toEqual(['Text is missing']);
		expect(stepProblems(schema, false, { kind: 'say', form: 'say', text: 'x', color: 3 })).toEqual(['Color does not belong to this form']);
		expect(stepProblems(schema, false, { kind: 'faction', form: 'quest', faction: 1, value: 2001, temp: 0 })).toEqual(['Value must be from -2000 to 2000']);
		expect(stepProblems(schema, false, { kind: 'item', form: 'bogus', item: 5 })[0]).toContain('form must be one of');
		expect(stepProblems(schema, false, { kind: 'exp', amount: 5, extra: 1 })).toEqual(['unknown argument "extra"']);
		expect(stepProblems(schema, false, { kind: 'nope' })).toEqual(['nope is not an action kind']);
		expect(stepProblems(schema, false, { kind: 'item_random', items: [5] })[0]).toContain('needs 2 to 32');
		expect(stepProblems(schema, true, { kind: 'qglobal', name: 'f', op: 'set', value: 1 })).toEqual(['Value does not belong to this form']);
		expect(stepProblems(schema, true, { kind: 'gm', value: true, not: true })).toEqual([]);
		expect(stepProblems(schema, false, { kind: 'ding', not: true })).toEqual(['an action has no "not"']);
	});

	it('finds no problem in the fixtures but the unknown kind', () => {
		for (const text of [tillin, edge]) {
			const q = parseQuest(text);
			for (const r of [...q.say, ...q.trade]) {
				for (const c of r.conditions) expect(stepProblems(schema, true, c)).toEqual([]);
				for (const a of r.actions) if (a.kind !== 'zzz_future') expect(stepProblems(schema, false, a)).toEqual([]);
			}
		}
	});
});
